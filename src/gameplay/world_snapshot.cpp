#include <openglad/gameplay/world_snapshot.h>

#include <openglad/core/util.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/gameplay_context.h>
#include <openglad/gameplay/guy.h>
#include <openglad/gameplay/lobby_state.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/net_constants.h>
#include <openglad/gameplay/obmap.h>
#include <openglad/gameplay/sim_event_log.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>
#include <openglad/gameplay/weap.h>
#include <openglad/core/zlib_api.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace
{

using EntityStorage = GameWorld::EntityList::Storage;
using EntitySnapshotLookup =
    std::unordered_map<std::uint32_t, const og::sim::EntitySnapshot*>;
using GuyStorage = std::unordered_map<std::int32_t, std::unique_ptr<guy>>;
using GuyLookup = std::unordered_map<std::int32_t, guy*>;
using EntityDirtyMask = og::sim::EntitySnapshotDirtyMask;

constexpr std::size_t kMessageHeaderSize = og::sim::kTransportHeaderSize;
constexpr std::size_t kDeltaWirePayloadHeaderSize =
    og::sim::kDeltaPayloadHeaderSize;
constexpr std::size_t kZlibChunkSize = 4096;
constexpr std::size_t kMaxDecompressedPayloadBytes = og::sim::kMaxMessagePayloadBytes;
constexpr std::uint32_t kMaxSnapshotStringBytes = 1024;
constexpr std::uint32_t kMaxGridCellCount = 255U * 255U;
constexpr std::uint32_t kMaxGridDirtyTileCount = kMaxGridCellCount;
constexpr std::uint32_t kMaxGuySnapshotCount = 4096;
constexpr std::uint32_t kMaxEntitySnapshotCount = 16384;
constexpr std::uint32_t kMaxRemovedEntityCount = 16384;
// The tail holds every level of a mission but the entry level.
constexpr std::size_t kMaxMemberSnapshotCount =
    static_cast<std::size_t>(og::mission::kMaxLevels - 1);
constexpr std::uint8_t kDeltaPayloadSupportedFlags =
    og::sim::kDeltaPayloadUncompressedFlag;
constexpr std::uint8_t kDeltaEntityHasDirtyWord1Flag = 0x01;
constexpr EntityDirtyMask kAllEntityFieldsDirty = {~0ULL, ~0ULL};

bool entity_delta_is_removal(const og::sim::EntitySnapshot& snapshot) noexcept
{
    return snapshot.dirty_mask[0] == 0 && snapshot.dirty_mask[1] == 0;
}

class ByteReader
{
public:
    ByteReader(const std::uint8_t* data,
               std::size_t size,
               const char* source_name)
        : cursor_(data)
        , end_(data + size)
        , source_name_(source_name)
    {
    }

    std::size_t remaining() const noexcept
    {
        return static_cast<std::size_t>(end_ - cursor_);
    }

    std::uint8_t read_u8(const char* field_name)
    {
        require(1, field_name);
        return *cursor_++;
    }

    bool read_bool(const char* field_name)
    {
        return read_u8(field_name) != 0;
    }

    std::uint16_t read_u16(const char* field_name)
    {
        require(2, field_name);
        const std::uint16_t value = static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(cursor_[0]) |
            (static_cast<std::uint16_t>(cursor_[1]) << 8));
        cursor_ += 2;
        return value;
    }

    std::int16_t read_i16(const char* field_name)
    {
        return static_cast<std::int16_t>(read_u16(field_name));
    }

    std::uint32_t read_u32(const char* field_name)
    {
        require(4, field_name);
        const std::uint32_t value =
            static_cast<std::uint32_t>(cursor_[0]) |
            (static_cast<std::uint32_t>(cursor_[1]) << 8) |
            (static_cast<std::uint32_t>(cursor_[2]) << 16) |
            (static_cast<std::uint32_t>(cursor_[3]) << 24);
        cursor_ += 4;
        return value;
    }

    std::int32_t read_i32(const char* field_name)
    {
        return static_cast<std::int32_t>(read_u32(field_name));
    }

    std::uint64_t read_u64(const char* field_name)
    {
        require(8, field_name);
        const std::uint64_t value =
            static_cast<std::uint64_t>(cursor_[0]) |
            (static_cast<std::uint64_t>(cursor_[1]) << 8) |
            (static_cast<std::uint64_t>(cursor_[2]) << 16) |
            (static_cast<std::uint64_t>(cursor_[3]) << 24) |
            (static_cast<std::uint64_t>(cursor_[4]) << 32) |
            (static_cast<std::uint64_t>(cursor_[5]) << 40) |
            (static_cast<std::uint64_t>(cursor_[6]) << 48) |
            (static_cast<std::uint64_t>(cursor_[7]) << 56);
        cursor_ += 8;
        return value;
    }

    float read_f32(const char* field_name)
    {
        const std::uint32_t bits = read_u32(field_name);
        float value = 0.0f;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }

    std::string read_string(const char* field_name)
    {
        const std::uint32_t length = read_u32(field_name);
        if (length > kMaxSnapshotStringBytes)
        {
            throw std::runtime_error(std::string(source_name_) +
                                     ": " + field_name +
                                     " exceeds maximum string length");
        }
        require(length, field_name);
        std::string value;
        value.resize(length);
        if (length > 0)
        {
            std::memcpy(value.data(), cursor_, length);
            cursor_ += length;
        }
        return value;
    }

    std::vector<std::uint8_t> read_bytes(std::size_t count, const char* field_name)
    {
        require(count, field_name);
        std::vector<std::uint8_t> value(count);
        if (count > 0)
        {
            std::memcpy(value.data(), cursor_, count);
            cursor_ += count;
        }
        return value;
    }

    void finish(const char* context) const
    {
        if (cursor_ != end_)
        {
            throw std::runtime_error(std::string(context) +
                                     ": trailing bytes remain in " +
                                     source_name_);
        }
    }

private:
    void require(std::size_t count, const char* field_name)
    {
        if (remaining() < count)
        {
            throw std::runtime_error(std::string(source_name_) +
                                     ": truncated while reading " +
                                     field_name);
        }
    }

    const std::uint8_t* cursor_ = nullptr;
    const std::uint8_t* end_ = nullptr;
    const char* source_name_ = nullptr;
};

std::uint32_t read_bounded_count(ByteReader& reader,
                                 const char* field_name,
                                 std::uint32_t max_count,
                                 const char* context)
{
    const std::uint32_t count = reader.read_u32(field_name);
    if (count > max_count)
    {
        throw std::runtime_error(std::string(context) + " exceeds maximum count");
    }
    return count;
}

std::size_t grid_cell_count(std::uint8_t width, std::uint8_t height) noexcept
{
    return static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
}

// The grid helpers below serve the entry level's grid (WorldSnapshot) and
// every other level's (MemberSnapshot, the tail) alike: one rule for both.
template <typename GridSnapshot>
bool has_materialized_grid(const GridSnapshot& snapshot) noexcept
{
    if (snapshot.grid_width == 0 || snapshot.grid_height == 0)
        return false;

    return snapshot.full_grid_data.size() ==
           grid_cell_count(snapshot.grid_width, snapshot.grid_height);
}

// Only called on a baseline that has a materialized grid (apply_delta
// returns before it otherwise, and only writes elements in between).
template <typename GridSnapshot>
void normalize_materialized_grid(GridSnapshot& snapshot)
{
    snapshot.grid_dirty = true;
    snapshot.grid_full_resend = true;
    snapshot.grid_dirty_tiles.clear();
}

void append_u8(std::vector<std::uint8_t>& buffer, std::uint8_t value)
{
    buffer.push_back(value);
}

void append_bool(std::vector<std::uint8_t>& buffer, bool value)
{
    append_u8(buffer, value ? 1U : 0U);
}

void append_u16(std::vector<std::uint8_t>& buffer, std::uint16_t value)
{
    buffer.push_back(static_cast<std::uint8_t>(value & 0xffu));
    buffer.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffu));
}

void append_i16(std::vector<std::uint8_t>& buffer, std::int16_t value)
{
    append_u16(buffer, static_cast<std::uint16_t>(value));
}

void append_u32(std::vector<std::uint8_t>& buffer, std::uint32_t value)
{
    buffer.push_back(static_cast<std::uint8_t>(value & 0xffu));
    buffer.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffu));
    buffer.push_back(static_cast<std::uint8_t>((value >> 16) & 0xffu));
    buffer.push_back(static_cast<std::uint8_t>((value >> 24) & 0xffu));
}

void append_i32(std::vector<std::uint8_t>& buffer, std::int32_t value)
{
    append_u32(buffer, static_cast<std::uint32_t>(value));
}

void append_f32(std::vector<std::uint8_t>& buffer, float value)
{
    std::uint32_t bits = 0;
    static_assert(sizeof(bits) == sizeof(value));
    std::memcpy(&bits, &value, sizeof(bits));
    append_u32(buffer, bits);
}

void append_bytes(std::vector<std::uint8_t>& buffer,
                  const std::uint8_t* data,
                  std::size_t size)
{
    buffer.insert(buffer.end(), data, data + size);
}

void append_string(std::vector<std::uint8_t>& buffer, const std::string& value)
{
    if (value.size() > std::numeric_limits<std::uint32_t>::max())
    {
        throw std::runtime_error("snapshot serialization: string field exceeds 32-bit length");
    }

    append_u32(buffer, static_cast<std::uint32_t>(value.size()));
    append_bytes(buffer,
                 reinterpret_cast<const std::uint8_t*>(value.data()),
                 value.size());
}

// Mask bits at or above og::dirty::FIELD_COUNT name no field. Keyframe
// captures set every bit of both words, so the walk below drops them exactly
// like the ascending 0..FIELD_COUNT loop it replaced.
constexpr std::array<std::uint64_t, og::sim::kEntitySnapshotDirtyMaskWords>
build_dirty_mask_valid_bits()
{
    std::array<std::uint64_t, og::sim::kEntitySnapshotDirtyMaskWords> words{};
    for (std::size_t word = 0; word < words.size(); ++word)
    {
        const std::size_t low_bit = word * 64;
        if (low_bit >= og::dirty::FIELD_COUNT)
            continue;

        const std::size_t count = og::dirty::FIELD_COUNT - low_bit;
        words[word] = (count >= 64) ? ~0ULL : ((1ULL << count) - 1ULL);
    }
    return words;
}

constexpr auto kDirtyMaskValidBits = build_dirty_mask_valid_bits();

// Visits the set field bits in ascending index order -- the order every
// serialized entity record is pinned to.
template <typename Visitor>
void for_each_dirty_field_bit(const std::uint64_t* mask, Visitor&& visit)
{
    for (std::size_t word = 0; word < og::sim::kEntitySnapshotDirtyMaskWords; ++word)
    {
        std::uint64_t bits = mask[word] & kDirtyMaskValidBits[word];
        while (bits != 0)
        {
            const std::size_t bit_offset =
                static_cast<std::size_t>(std::countr_zero(bits));
            bits &= bits - 1;
            visit(static_cast<std::uint8_t>(word * 64 + bit_offset));
        }
    }
}

constexpr std::array<const og::sim::EntitySnapshotFieldDesc*, og::dirty::FIELD_COUNT>
build_field_desc_by_bit()
{
    std::array<const og::sim::EntitySnapshotFieldDesc*, og::dirty::FIELD_COUNT> table{};
    for (const og::sim::EntitySnapshotFieldDesc& desc : og::sim::kEntitySnapshotFields)
        table[desc.bit_index] = &desc;
    return table;
}

constexpr auto kFieldDescByBit = build_field_desc_by_bit();

// Manual bits (and out-of-range indices) stay null, the same miss the table
// scan this replaced reported.
const og::sim::EntitySnapshotFieldDesc* find_field_desc(std::uint8_t bit_index)
{
    return (bit_index < og::dirty::FIELD_COUNT) ? kFieldDescByBit[bit_index] : nullptr;
}

// One wire write: `size` bytes read out of the EntitySnapshot at `offset` and
// emitted little-endian.
struct EntityFieldWriteStep
{
    std::uint16_t offset = 0;
    std::uint8_t size = 0;
};

constexpr std::size_t kEntityFieldStepCapacity =
    og::sim::kEntitySnapshotTrackedFieldCount + NUM_SPECIALS;

struct EntityFieldWirePlan
{
    std::array<EntityFieldWriteStep, kEntityFieldStepCapacity> steps{};
    // Slice of `steps` a dirty bit contributes, and the bytes it emits.
    std::array<std::uint16_t, og::dirty::FIELD_COUNT> step_start{};
    std::array<std::uint8_t, og::dirty::FIELD_COUNT> step_count{};
    std::array<std::uint8_t, og::dirty::FIELD_COUNT> wire_bytes{};
    std::size_t all_fields_bytes = 0;
};

// Flattens the per-bit rules into offset/size writes: the entity-id bit rides
// the record header and emits no field bytes, the two manual bits live outside
// kEntitySnapshotFields, and the special-cost array expands to one write per
// element so every step is a single scalar.
constexpr EntityFieldWirePlan build_entity_field_wire_plan()
{
    EntityFieldWirePlan plan{};
    std::uint16_t next_step = 0;
    for (std::uint8_t bit = 0; bit < og::dirty::FIELD_COUNT; ++bit)
    {
        plan.step_start[bit] = next_step;
        if (bit == og::dirty::BIT_ENTITY_ID)
            continue;

        if (bit == og::dirty::BIT_SPECIAL_COST)
        {
            for (std::size_t i = 0; i < NUM_SPECIALS; ++i)
            {
                plan.steps[next_step++] = {
                    static_cast<std::uint16_t>(
                        offsetof(og::sim::EntitySnapshot, special_cost) +
                        i * sizeof(std::uint16_t)),
                    static_cast<std::uint8_t>(sizeof(std::uint16_t))};
            }
            plan.step_count[bit] = static_cast<std::uint8_t>(NUM_SPECIALS);
        }
        else if (bit == og::dirty::BIT_REGEN_DELAY)
        {
            plan.steps[next_step++] = {
                static_cast<std::uint16_t>(
                    offsetof(og::sim::EntitySnapshot, regen_delay)),
                static_cast<std::uint8_t>(sizeof(std::int32_t))};
            plan.step_count[bit] = 1;
        }
        else if (bit == og::dirty::BIT_DO_BOUNCE)
        {
            plan.steps[next_step++] = {
                static_cast<std::uint16_t>(
                    offsetof(og::sim::EntitySnapshot, do_bounce)),
                static_cast<std::uint8_t>(sizeof(std::int32_t))};
            plan.step_count[bit] = 1;
        }
        else
        {
            const og::sim::EntitySnapshotFieldDesc* const desc = kFieldDescByBit[bit];
            plan.steps[next_step++] = {desc->snap_offset, desc->size};
            plan.step_count[bit] = 1;
        }

        for (std::uint16_t i = 0; i < plan.step_count[bit]; ++i)
        {
            plan.wire_bytes[bit] = static_cast<std::uint8_t>(
                plan.wire_bytes[bit] +
                plan.steps[plan.step_start[bit] + i].size);
        }
        plan.all_fields_bytes += plan.wire_bytes[bit];
    }
    return plan;
}

constexpr EntityFieldWirePlan kEntityFieldWirePlan = build_entity_field_wire_plan();

constexpr bool entity_field_wire_plan_is_valid()
{
    std::size_t total_steps = 0;
    for (std::uint8_t bit = 0; bit < og::dirty::FIELD_COUNT; ++bit)
    {
        total_steps += kEntityFieldWirePlan.step_count[bit];

        std::size_t bytes = 0;
        for (std::uint16_t i = 0; i < kEntityFieldWirePlan.step_count[bit]; ++i)
        {
            const EntityFieldWriteStep& step =
                kEntityFieldWirePlan.steps[kEntityFieldWirePlan.step_start[bit] + i];
            if (step.size != 1 && step.size != 2 && step.size != 4)
                return false;
            if (static_cast<std::size_t>(step.offset) + step.size >
                sizeof(og::sim::EntitySnapshot))
                return false;
            bytes += step.size;
        }

        if (bytes != kEntityFieldWirePlan.wire_bytes[bit])
            return false;
    }

    return total_steps <= kEntityFieldStepCapacity;
}

static_assert(entity_field_wire_plan_is_valid(),
              "entity field wire plan drift -- every step must be an in-bounds "
              "1/2/4-byte EntitySnapshot read");

std::uint8_t* write_u32_le(std::uint8_t* out, std::uint32_t value)
{
    out[0] = static_cast<std::uint8_t>(value & 0xffu);
    out[1] = static_cast<std::uint8_t>((value >> 8) & 0xffu);
    out[2] = static_cast<std::uint8_t>((value >> 16) & 0xffu);
    out[3] = static_cast<std::uint8_t>((value >> 24) & 0xffu);
    return out + 4;
}

std::uint8_t* write_u64_le(std::uint8_t* out, std::uint64_t value)
{
    for (int i = 0; i < 8; ++i)
        out[i] = static_cast<std::uint8_t>((value >> (i * 8)) & 0xffu);
    return out + 8;
}

// Host byte order never reaches the wire: every scalar is composed
// little-endian byte by byte, exactly as the append_* writers do. `size` is
// 1, 2 or 4: entity_field_wire_plan_is_valid() (static_assert above) admits
// no other step width, so the 4-byte write is the remaining case.
std::uint8_t* write_field_le(std::uint8_t* out,
                             const std::uint8_t* src,
                             std::uint8_t size)
{
    switch (size)
    {
    case 1:
        out[0] = *src;
        return out + 1;
    case 2:
    {
        std::uint16_t value = 0;
        std::memcpy(&value, src, sizeof(value));
        out[0] = static_cast<std::uint8_t>(value & 0xffu);
        out[1] = static_cast<std::uint8_t>((value >> 8) & 0xffu);
        return out + 2;
    }
    default:
        break;
    }
    std::uint32_t value = 0;
    std::memcpy(&value, src, sizeof(value));
    return write_u32_le(out, value);
}

void read_raw_trivial_field(ByteReader& reader,
                            void* dst,
                            std::size_t size,
                            const char* field_name)
{
    switch (size)
    {
    case 1:
    {
        const std::uint8_t value = reader.read_u8(field_name);
        std::memcpy(dst, &value, sizeof(value));
        return;
    }
    case 2:
    {
        const std::uint16_t value = reader.read_u16(field_name);
        std::memcpy(dst, &value, sizeof(value));
        return;
    }
    default:
        break;
    }
    // 4 bytes: the only width left (see write_field_le).
    const std::uint32_t value = reader.read_u32(field_name);
    std::memcpy(dst, &value, sizeof(value));
}

void deserialize_entity_field(ByteReader& reader,
                              og::sim::EntitySnapshot& snapshot,
                              std::uint8_t bit_index)
{
    switch (bit_index)
    {
    case og::dirty::BIT_ENTITY_ID:
        return;
    case og::dirty::BIT_REGEN_DELAY:
        snapshot.regen_delay = reader.read_i32("entity.regen_delay");
        return;
    case og::dirty::BIT_SPECIAL_COST:
        for (int i = 0; i < NUM_SPECIALS; ++i)
            snapshot.special_cost[i] = reader.read_u16("entity.special_cost");
        return;
    case og::dirty::BIT_DO_BOUNCE:
        snapshot.do_bounce = reader.read_i32("entity.do_bounce");
        return;
    default:
        break;
    }

    // Non-null: bit_index < FIELD_COUNT (for_each_dirty_field_bit masks with
    // kDirtyMaskValidBits), the manual bits returned above, and
    // entity_snapshot_field_table_is_valid() gives every other bit a desc.
    const og::sim::EntitySnapshotFieldDesc* const field = find_field_desc(bit_index);

    std::uint8_t* const dst =
        reinterpret_cast<std::uint8_t*>(&snapshot) + field->snap_offset;
    read_raw_trivial_field(reader, dst, field->size, "entity.field");
}

std::size_t entity_fields_wire_size(const std::uint64_t* dirty_mask)
{
    std::size_t total = 0;
    for_each_dirty_field_bit(dirty_mask, [&total](std::uint8_t bit) {
        total += kEntityFieldWirePlan.wire_bytes[bit];
    });
    return total;
}

// Writes exactly entity_fields_wire_size(dirty_mask) bytes at `out`.
std::uint8_t* write_entity_fields(std::uint8_t* out,
                                  const og::sim::EntitySnapshot& snapshot,
                                  const std::uint64_t* dirty_mask)
{
    const std::uint8_t* const base =
        reinterpret_cast<const std::uint8_t*>(&snapshot);
    for_each_dirty_field_bit(dirty_mask, [&out, base](std::uint8_t bit) {
        const std::uint16_t start = kEntityFieldWirePlan.step_start[bit];
        const std::uint8_t count = kEntityFieldWirePlan.step_count[bit];
        for (std::uint8_t i = 0; i < count; ++i)
        {
            const EntityFieldWriteStep& step =
                kEntityFieldWirePlan.steps[start + i];
            out = write_field_le(out, base + step.offset, step.size);
        }
    });
    return out;
}

void deserialize_entity_fields(ByteReader& reader,
                               og::sim::EntitySnapshot& snapshot,
                               const std::uint64_t* dirty_mask)
{
    for_each_dirty_field_bit(dirty_mask, [&reader, &snapshot](std::uint8_t bit) {
        deserialize_entity_field(reader, snapshot, bit);
    });
}

} // namespace

void og::sim::copy_entity_field(og::sim::EntitySnapshot& dst,
                                const og::sim::EntitySnapshot& src,
                                std::uint8_t bit_index)
{
    switch (bit_index)
    {
    case og::dirty::BIT_ENTITY_ID:
        dst.entity_id = src.entity_id;
        return;
    case og::dirty::BIT_REGEN_DELAY:
        dst.regen_delay = src.regen_delay;
        return;
    case og::dirty::BIT_DO_BOUNCE:
        dst.do_bounce = src.do_bounce;
        return;
    default:
        break;
    }

    // Non-null for the same reason as in deserialize_entity_field.
    const og::sim::EntitySnapshotFieldDesc* const field = find_field_desc(bit_index);

    std::memcpy(reinterpret_cast<std::uint8_t*>(&dst) + field->snap_offset,
                reinterpret_cast<const std::uint8_t*>(&src) + field->snap_offset,
                field->size);
}

namespace
{

void apply_entity_delta_fields(og::sim::EntitySnapshot& baseline,
                               const og::sim::EntitySnapshot& delta)
{
    for_each_dirty_field_bit(delta.dirty_mask, [&baseline, &delta](std::uint8_t bit) {
        og::sim::copy_entity_field(baseline, delta, bit);
    });
}

void serialize_guy_snapshot(std::vector<std::uint8_t>& buffer,
                            const og::sim::GuySnapshot& snapshot)
{
    append_i32(buffer, snapshot.guy_id);
    append_string(buffer, snapshot.name);
    append_u8(buffer, snapshot.family);
    append_i16(buffer, snapshot.strength);
    append_i16(buffer, snapshot.dexterity);
    append_i16(buffer, snapshot.constitution);
    append_i16(buffer, snapshot.intelligence);
    append_i16(buffer, snapshot.armor);
    append_u32(buffer, snapshot.exp);
    append_i16(buffer, snapshot.kills);
    append_i32(buffer, snapshot.level_kills);
    append_i32(buffer, snapshot.total_damage);
    append_i32(buffer, snapshot.total_hits);
    append_i32(buffer, snapshot.total_shots);
    append_i16(buffer, snapshot.teamnum);
    append_f32(buffer, snapshot.scen_damage);
    append_i16(buffer, snapshot.scen_kills);
    append_f32(buffer, snapshot.scen_damage_taken);
    append_f32(buffer, snapshot.scen_min_hp);
    append_i16(buffer, snapshot.scen_shots);
    append_i16(buffer, snapshot.scen_hits);
    append_i16(buffer, snapshot.level);
    append_u8(buffer, snapshot.owner_player_index);
    append_u8(buffer, snapshot.owner_save_slot);
    for (const std::uint8_t byte : snapshot.belt)
        append_u8(buffer, byte);
}

og::sim::GuySnapshot deserialize_guy_snapshot(ByteReader& reader)
{
    og::sim::GuySnapshot snapshot;
    snapshot.guy_id = reader.read_i32("guy.guy_id");
    snapshot.name = reader.read_string("guy.name");
    snapshot.family = reader.read_u8("guy.family");
    snapshot.strength = reader.read_i16("guy.strength");
    snapshot.dexterity = reader.read_i16("guy.dexterity");
    snapshot.constitution = reader.read_i16("guy.constitution");
    snapshot.intelligence = reader.read_i16("guy.intelligence");
    snapshot.armor = reader.read_i16("guy.armor");
    snapshot.exp = reader.read_u32("guy.exp");
    snapshot.kills = reader.read_i16("guy.kills");
    snapshot.level_kills = reader.read_i32("guy.level_kills");
    snapshot.total_damage = reader.read_i32("guy.total_damage");
    snapshot.total_hits = reader.read_i32("guy.total_hits");
    snapshot.total_shots = reader.read_i32("guy.total_shots");
    snapshot.teamnum = reader.read_i16("guy.teamnum");
    snapshot.scen_damage = reader.read_f32("guy.scen_damage");
    snapshot.scen_kills = reader.read_i16("guy.scen_kills");
    snapshot.scen_damage_taken = reader.read_f32("guy.scen_damage_taken");
    snapshot.scen_min_hp = reader.read_f32("guy.scen_min_hp");
    snapshot.scen_shots = reader.read_i16("guy.scen_shots");
    snapshot.scen_hits = reader.read_i16("guy.scen_hits");
    snapshot.level = reader.read_i16("guy.level");
    snapshot.owner_player_index = reader.read_u8("guy.owner_player_index");
    snapshot.owner_save_slot = reader.read_u8("guy.owner_save_slot");
    for (std::uint8_t& byte : snapshot.belt)
        byte = reader.read_u8("guy.belt");
    return snapshot;
}

// Respawn-engine block (snapshot v10). Bound-and-throw on both directions:
// snapshot input is attacker-controlled (anchors <= 16/team, queue <= 64).
void serialize_respawn_state(std::vector<std::uint8_t>& buffer,
                             const og::sim::WorldSnapshot& snapshot)
{
    const og::sim::RespawnState& respawn = snapshot.respawn;
    append_u16(buffer, respawn.respawn_ticks);
    append_u16(buffer, respawn.respawn_serial);

    for (int team = 0; team < 4; ++team)
    {
        if (respawn.anchor_count[team] > og::sim::kRespawnMaxAnchorsPerTeam)
        {
            throw std::runtime_error(
                "snapshot serialization: respawn anchor count exceeds maximum");
        }
        append_u8(buffer, respawn.anchor_count[team]);
        for (int i = 0; i < respawn.anchor_count[team]; ++i)
        {
            append_i16(buffer, respawn.anchor_x[team][i]);
            append_i16(buffer, respawn.anchor_y[team][i]);
            append_u8(buffer, respawn.anchor_level[team][i]);
        }
    }

    if (respawn.respawn_queue.size() >
        static_cast<std::size_t>(og::sim::kRespawnMaxQueueEntries))
    {
        throw std::runtime_error(
            "snapshot serialization: respawn queue exceeds maximum");
    }
    append_u8(buffer, static_cast<std::uint8_t>(respawn.respawn_queue.size()));
    for (const og::sim::RespawnEntry& entry : respawn.respawn_queue)
    {
        append_u8(buffer, entry.kind);
        append_u8(buffer, entry.team);
        append_u8(buffer, entry.family);
        append_u8(buffer, entry.level);
        append_u16(buffer, entry.ticks_left);
        append_u32(buffer, entry.walker_entity_id);
        append_i16(buffer, entry.x);
        append_i16(buffer, entry.y);
        append_u8(buffer, entry.level_index);
    }
}

void deserialize_respawn_state(ByteReader& reader,
                               og::sim::WorldSnapshot& snapshot)
{
    og::sim::RespawnState& respawn = snapshot.respawn;
    respawn.respawn_ticks = reader.read_u16("world.respawn_ticks");
    respawn.respawn_serial = reader.read_u16("world.respawn_serial");

    for (int team = 0; team < 4; ++team)
    {
        respawn.anchor_count[team] = reader.read_u8("world.respawn_anchor_count");
        if (respawn.anchor_count[team] > og::sim::kRespawnMaxAnchorsPerTeam)
        {
            throw std::runtime_error(
                "respawn anchor count exceeds maximum count");
        }
        for (int i = 0; i < respawn.anchor_count[team]; ++i)
        {
            respawn.anchor_x[team][i] = reader.read_i16("respawn_anchor.x");
            respawn.anchor_y[team][i] = reader.read_i16("respawn_anchor.y");
            respawn.anchor_level[team][i] = reader.read_u8("respawn_anchor.level");
        }
    }

    const std::uint8_t queue_size = reader.read_u8("world.respawn_queue_size");
    if (queue_size > og::sim::kRespawnMaxQueueEntries)
    {
        throw std::runtime_error("respawn queue exceeds maximum count");
    }
    respawn.respawn_queue.clear();
    respawn.respawn_queue.reserve(queue_size);
    for (std::uint8_t i = 0; i < queue_size; ++i)
    {
        og::sim::RespawnEntry entry;
        // Clamp-on-read, the discipline the rest of the v10 surface applies at
        // apply time: a crafted queue entry drives classic_fire_respawn, which
        // spawns from family/level and revives at x/y. team stays a full byte
        // on purpose — classic levels field arbitrary team bytes and every
        // consumer takes the whole range (set_team_num is uint8).
        //
        // kind: only 0 (revive walker_entity_id) and 1 (spawn family/level)
        // exist; classic_fire_respawn treats everything non-zero as AI, so
        // collapse unknown values onto that arm instead of leaving a value no
        // reader can name.
        const std::uint8_t kind = reader.read_u8("respawn_entry.kind");
        entry.kind = (kind > 1) ? std::uint8_t{1} : kind;
        entry.team = reader.read_u8("respawn_entry.team");
        // family indexes the per-family tables (descriptors, graphics, names)
        // exactly like the entity block's family. Every value a wire byte can
        // carry is in range, so a queued respawn of a class-pack family
        // (`wire_id: auto`, ids from NUM_FAMILIES up) keeps its family instead
        // of coming back as family 0 on every peer. The static_assert is the
        // clamp: shrink the registries below a byte and this stops compiling
        // until a runtime range check is put back.
        static_assert(NUM_FAMILY_SLOTS > 255,
                      "a wire family byte must always index a real slot");
        entry.family = reader.read_u8("respawn_entry.family");
        // level feeds set_level/set_difficulty; 0 is not a legal walker level
        // (the struct's own default is 1).
        const std::uint8_t level = reader.read_u8("respawn_entry.level");
        entry.level = (level == 0) ? std::uint8_t{1} : level;
        entry.ticks_left = reader.read_u16("respawn_entry.ticks_left");
        entry.walker_entity_id = reader.read_u32("respawn_entry.walker_entity_id");
        // x/y use -1/-1 as the "no recorded spot" sentinel and the fire path
        // rejects a negative half; collapse a half-negative pair like the
        // entity block's spawn_x/spawn_y so a crafted entry cannot invent one.
        const std::int16_t x = reader.read_i16("respawn_entry.x");
        const std::int16_t y = reader.read_i16("respawn_entry.y");
        entry.x = (x < 0 || y < 0) ? std::int16_t{-1} : x;
        entry.y = (x < 0 || y < 0) ? std::int16_t{-1} : y;
        // level_index is uint8 (>= 0) and is kept as it came: the upper bound
        // is a property of the mission, not the wire, and every reader asks
        // og::mission::level_at, which answers no level for an index the
        // mission does not hold (a bot's respawn is then fielded in the entry
        // level). A clamp here would need the level count, which apply cannot
        // promise is known yet.
        entry.level_index = reader.read_u8("respawn_entry.level_index");
        respawn.respawn_queue.push_back(entry);
    }
}

// Scripted-mode block (snapshot v10): ModeState replicated wholesale, fixed
// size (no counts to bound). Text bytes ride raw; NUL termination is enforced
// on deserialize so a crafted payload cannot smuggle unterminated text into
// the HUD renderers.
void serialize_mode_state(std::vector<std::uint8_t>& buffer,
                          const og::sim::WorldSnapshot& snapshot)
{
    const og::sim::ModeState& mode = snapshot.mode;
    append_bool(buffer, mode.active);
    append_bool(buffer, mode.init_attempted);
    append_bool(buffer, mode.win_latched);
    append_u8(buffer, static_cast<std::uint8_t>(mode.winner_team));
    append_bool(buffer, mode.winner_is_player);
    append_u8(buffer, static_cast<std::uint8_t>(mode.win_ending));
    append_i16(buffer, mode.win_next_level);
    for (char c : mode.name)
        append_u8(buffer, static_cast<std::uint8_t>(c));
    for (std::int32_t var : mode.vars)
        append_i32(buffer, var);
    for (const og::sim::ModeHudLine& line : mode.hud)
    {
        append_u8(buffer, line.team);
        for (char c : line.text)
            append_u8(buffer, static_cast<std::uint8_t>(c));
    }
    for (const og::sim::ModeBeacon& beacon : mode.beacons)
    {
        append_i32(buffer, beacon.entity_id);
        append_u8(buffer, beacon.team);
    }
    // Snapshot v13 appends the camera-view slots LAST inside the mode block,
    // so every raw payload-offset pin that addresses the scalars, name, vars,
    // HUD lines or beacons keeps its number (only the block's total size and
    // the match knobs that follow it move).
    for (const og::sim::ModeCameraView& camera : mode.cameras)
    {
        append_i32(buffer, camera.entity_id);
        append_u8(buffer, camera.style);
    }
}

void deserialize_mode_state(ByteReader& reader, og::sim::WorldSnapshot& snapshot)
{
    og::sim::ModeState& mode = snapshot.mode;
    mode.active = reader.read_bool("world.mode_active");
    mode.init_attempted = reader.read_bool("world.mode_init_attempted");
    mode.win_latched = reader.read_bool("world.mode_win_latched");
    mode.winner_team =
        static_cast<std::int8_t>(reader.read_u8("world.mode_winner_team"));
    mode.winner_is_player = reader.read_bool("world.mode_winner_is_player");
    mode.win_ending =
        static_cast<std::int8_t>(reader.read_u8("world.mode_win_ending"));
    mode.win_next_level = reader.read_i16("world.mode_win_next_level");
    for (char& c : mode.name)
        c = static_cast<char>(reader.read_u8("mode.name"));
    mode.name.back() = '\0';
    for (std::int32_t& var : mode.vars)
        var = reader.read_i32("mode.vars");
    for (og::sim::ModeHudLine& line : mode.hud)
    {
        line.team = reader.read_u8("mode_hud.team");
        for (char& c : line.text)
            c = static_cast<char>(reader.read_u8("mode_hud.text"));
        line.text.back() = '\0';
    }
    for (og::sim::ModeBeacon& beacon : mode.beacons)
    {
        beacon.entity_id = reader.read_i32("mode_beacon.entity_id");
        beacon.team = reader.read_u8("mode_beacon.team");
    }
    for (og::sim::ModeCameraView& camera : mode.cameras)
    {
        camera.entity_id = reader.read_i32("mode_camera.entity_id");
        camera.style = reader.read_u8("mode_camera.style");
        // Read-side defense in the same shape as the NUL re-termination
        // above: the binding only ever writes kCameraStyleAuto/Inset, so this
        // is the identity for every legitimately-written value and round-trip
        // equality still holds under VALIDATE_SERIALIZATION. A crafted byte
        // outside the range collapses onto auto rather than selecting a
        // geometry path no renderer names. entity_id needs no clamp: an
        // unknown or negative id simply fails find_by_id.
        if (camera.style > og::sim::kCameraStyleMax)
            camera.style = og::sim::kCameraStyleAuto;
    }
}

void serialize_match_knobs(std::vector<std::uint8_t>& buffer,
                           const og::sim::WorldSnapshot& snapshot)
{
    append_i16(buffer, snapshot.ctf_requested_team_count);
    append_i16(buffer, snapshot.ctf_requested_capture_limit);
    append_i16(buffer, snapshot.ctf_requested_respawn_ticks);
    append_i16(buffer, snapshot.ctf_requested_strip_scenario_troops);
    // Snapshot v11 appends the time limit LAST: every raw payload-offset pin
    // that addresses the respawn/mode blocks keeps its number.
    append_i16(buffer, snapshot.ctf_requested_time_limit);
    // Snapshot v12 appends the eight per-team band knobs LAST, for the same
    // reason v11 appended the time limit: every raw payload-offset pin that
    // addresses the respawn/mode blocks keeps its number.
    for (const std::int16_t squad : snapshot.ctf_requested_fill)
        append_i16(buffer, squad);
    for (const std::int16_t level : snapshot.ctf_requested_map_units)
        append_i16(buffer, level);
}

void deserialize_match_knobs(ByteReader& reader,
                             og::sim::WorldSnapshot& snapshot)
{
    snapshot.ctf_requested_team_count =
        reader.read_i16("world.ctf_requested_team_count");
    snapshot.ctf_requested_capture_limit =
        reader.read_i16("world.ctf_requested_capture_limit");
    snapshot.ctf_requested_respawn_ticks =
        reader.read_i16("world.ctf_requested_respawn_ticks");
    snapshot.ctf_requested_strip_scenario_troops =
        reader.read_i16("world.ctf_requested_strip_scenario_troops");
    snapshot.ctf_requested_time_limit =
        reader.read_i16("world.ctf_requested_time_limit");
    for (std::int16_t& squad : snapshot.ctf_requested_fill)
        squad = reader.read_i16("world.ctf_requested_fill");
    for (std::int16_t& level : snapshot.ctf_requested_map_units)
        level = reader.read_i16("world.ctf_requested_map_units");
}

// `snapshot_hash` is passed in rather than read off the snapshot: the hash
// payload serializes the same world block with the field zeroed.
void serialize_world_state(std::vector<std::uint8_t>& buffer,
                           const og::sim::WorldSnapshot& snapshot,
                           std::uint32_t snapshot_hash)
{
    append_u32(buffer, snapshot.tick_count);
    append_u32(buffer, snapshot.rng_state);
    append_u32(buffer, snapshot.level_tick_count);
    append_i16(buffer, snapshot.level_done);
    append_bool(buffer, snapshot.game_ended);
    append_u8(buffer, static_cast<std::uint8_t>(snapshot.end));
    append_bool(buffer, snapshot.retry);
    append_i16(buffer, snapshot.next_level);
    append_i16(buffer, snapshot.ending);
    append_i32(buffer, snapshot.enemy_freeze);
    append_u8(buffer, static_cast<std::uint8_t>(snapshot.timer_wait));
    append_i32(buffer, snapshot.living_count);
    append_f32(buffer, snapshot.control_hp);
    append_i16(buffer, snapshot.my_team);
    append_i16(buffer, snapshot.allied_mode);
    append_i16(buffer, snapshot.difficulty);
    append_bool(buffer, snapshot.withdraw_requested);
    append_i16(buffer, snapshot.withdraw_level);
    append_i32(buffer, snapshot.guy_id_counter);
    for (std::uint32_t score : snapshot.m_score)
        append_u32(buffer, score);
    append_u8(buffer, snapshot.current_palette_id);
    append_bool(buffer, snapshot.pending_exit_prompt);
    append_bool(buffer, snapshot.paused);
    append_u8(buffer, snapshot.pause_player_index);
    append_u8(buffer, snapshot.weather);
    append_u32(buffer, snapshot_hash);
    // Snapshot v10 block order: respawn engine, scripted-mode state, match
    // knobs. The raw payload-offset pins in test_mode_snapshot.cpp key off
    // this order.
    serialize_respawn_state(buffer, snapshot);
    serialize_mode_state(buffer, snapshot);
    serialize_match_knobs(buffer, snapshot);
    append_i16(buffer, snapshot.respawn_mode);
    append_i16(buffer, snapshot.generator_rate);
    // Snapshot v9: control policy + per-player machine map.
    append_u8(buffer, snapshot.control_policy);
    for (const std::uint8_t machine : snapshot.player_machine)
        append_u8(buffer, machine);
    // Snapshot v15: the New Specials setting.
    append_u8(buffer, snapshot.new_specials);
    // Snapshot v17: the Gameplay Fixes setting.
    append_u8(buffer, snapshot.gameplay_fixes);
}

void deserialize_world_state(ByteReader& reader, og::sim::WorldSnapshot& snapshot)
{
    snapshot.tick_count = reader.read_u32("world.tick_count");
    snapshot.rng_state = reader.read_u32("world.rng_state");
    snapshot.level_tick_count = reader.read_u32("world.level_tick_count");
    snapshot.level_done = reader.read_i16("world.level_done");
    snapshot.game_ended = reader.read_bool("world.game_ended");
    snapshot.end = static_cast<std::int8_t>(reader.read_u8("world.end"));
    snapshot.retry = reader.read_bool("world.retry");
    snapshot.next_level = reader.read_i16("world.next_level");
    snapshot.ending = reader.read_i16("world.ending");
    snapshot.enemy_freeze = reader.read_i32("world.enemy_freeze");
    snapshot.timer_wait = static_cast<std::int8_t>(reader.read_u8("world.timer_wait"));
    snapshot.living_count = reader.read_i32("world.living_count");
    snapshot.control_hp = reader.read_f32("world.control_hp");
    snapshot.my_team = reader.read_i16("world.my_team");
    snapshot.allied_mode = reader.read_i16("world.allied_mode");
    snapshot.difficulty = reader.read_i16("world.difficulty");
    snapshot.withdraw_requested = reader.read_bool("world.withdraw_requested");
    snapshot.withdraw_level = reader.read_i16("world.withdraw_level");
    snapshot.guy_id_counter = reader.read_i32("world.guy_id_counter");
    for (std::uint32_t& score : snapshot.m_score)
        score = reader.read_u32("world.m_score");
    snapshot.current_palette_id = reader.read_u8("world.current_palette_id");
    snapshot.pending_exit_prompt = reader.read_bool("world.pending_exit_prompt");
    snapshot.paused = reader.read_bool("world.paused");
    snapshot.pause_player_index = reader.read_u8("world.pause_player_index");
    snapshot.weather = reader.read_u8("world.weather");
    snapshot.snapshot_hash = reader.read_u32("world.snapshot_hash");
    deserialize_respawn_state(reader, snapshot);
    deserialize_mode_state(reader, snapshot);
    deserialize_match_knobs(reader, snapshot);
    snapshot.respawn_mode = reader.read_i16("world.respawn_mode");
    snapshot.generator_rate = reader.read_i16("world.generator_rate");
    snapshot.control_policy = reader.read_u8("world.control_policy");
    for (std::uint8_t& machine : snapshot.player_machine)
        machine = reader.read_u8("world.player_machine");
    snapshot.new_specials = reader.read_u8("world.new_specials");
    snapshot.gameplay_fixes = reader.read_u8("world.gameplay_fixes");
}

template <typename GridSnapshot>
void serialize_grid_state(std::vector<std::uint8_t>& buffer,
                          const GridSnapshot& snapshot)
{
    const std::size_t expected_grid_size =
        grid_cell_count(snapshot.grid_width, snapshot.grid_height);
    if (snapshot.grid_full_resend)
    {
        if (expected_grid_size == 0)
        {
            throw std::runtime_error(
                "snapshot serialization: full grid resend requires non-zero dimensions");
        }
        if (snapshot.full_grid_data.size() != expected_grid_size)
        {
            throw std::runtime_error(
                "snapshot serialization: full grid payload size does not match dimensions");
        }
    }
    else if (!snapshot.full_grid_data.empty())
    {
        throw std::runtime_error(
            "snapshot serialization: incremental grid update cannot carry full grid payload");
    }

    if (snapshot.grid_full_resend && !snapshot.grid_dirty)
    {
        throw std::runtime_error(
            "snapshot serialization: full grid resend requires grid_dirty");
    }
    if (!snapshot.grid_dirty && !snapshot.grid_dirty_tiles.empty())
    {
        throw std::runtime_error(
            "snapshot serialization: clean grid snapshot cannot carry dirty tiles");
    }

    append_u8(buffer, snapshot.grid_width);
    append_u8(buffer, snapshot.grid_height);
    append_bool(buffer, snapshot.grid_dirty);
    append_bool(buffer, snapshot.grid_full_resend);

    if (snapshot.full_grid_data.size() > std::numeric_limits<std::uint32_t>::max())
    {
        throw std::runtime_error("snapshot serialization: grid payload exceeds 32-bit length");
    }
    append_u32(buffer, static_cast<std::uint32_t>(snapshot.full_grid_data.size()));
    append_bytes(buffer, snapshot.full_grid_data.data(), snapshot.full_grid_data.size());

    if (snapshot.grid_dirty_tiles.size() > std::numeric_limits<std::uint32_t>::max())
    {
        throw std::runtime_error("snapshot serialization: grid dirty tile count exceeds 32-bit length");
    }
    append_u32(buffer, static_cast<std::uint32_t>(snapshot.grid_dirty_tiles.size()));
    for (const auto& tile : snapshot.grid_dirty_tiles)
    {
        if (tile.x < 0 || tile.y < 0 ||
            tile.x >= snapshot.grid_width || tile.y >= snapshot.grid_height)
        {
            throw std::runtime_error(
                "snapshot serialization: grid dirty tile is outside snapshot dimensions");
        }
        append_i16(buffer, tile.x);
        append_i16(buffer, tile.y);
        append_u8(buffer, tile.value);
    }
}

template <typename GridSnapshot>
void deserialize_grid_state(ByteReader& reader, GridSnapshot& snapshot)
{
    snapshot.grid_width = reader.read_u8("grid.grid_width");
    snapshot.grid_height = reader.read_u8("grid.grid_height");
    snapshot.grid_dirty = reader.read_bool("grid.grid_dirty");
    snapshot.grid_full_resend = reader.read_bool("grid.grid_full_resend");
    const std::uint32_t full_grid_size =
        read_bounded_count(reader, "grid.full_grid_size",
                           kMaxGridCellCount, "grid full payload");
    snapshot.full_grid_data =
        reader.read_bytes(full_grid_size, "grid.full_grid_data");

    const std::uint32_t dirty_tile_count =
        read_bounded_count(reader, "grid.dirty_tile_count",
                           kMaxGridDirtyTileCount, "grid dirty tile count");

    const std::size_t expected_grid_size =
        grid_cell_count(snapshot.grid_width, snapshot.grid_height);
    if (snapshot.grid_full_resend)
    {
        if (expected_grid_size == 0)
        {
            throw std::runtime_error(
                "grid full resend requires non-zero dimensions");
        }
        if (full_grid_size != expected_grid_size)
        {
            throw std::runtime_error(
                "grid full payload size does not match grid dimensions");
        }
    }
    else if (full_grid_size != 0)
    {
        throw std::runtime_error(
            "incremental grid update cannot include full grid payload");
    }

    if (snapshot.grid_full_resend && !snapshot.grid_dirty)
    {
        throw std::runtime_error(
            "grid full resend requires grid_dirty flag");
    }
    if (!snapshot.grid_dirty && dirty_tile_count != 0)
    {
        throw std::runtime_error(
            "clean grid snapshot cannot include dirty tiles");
    }

    snapshot.grid_dirty_tiles.clear();
    snapshot.grid_dirty_tiles.reserve(dirty_tile_count);
    for (std::uint32_t i = 0; i < dirty_tile_count; ++i)
    {
        og::sim::GridTileSnapshot tile;
        tile.x = reader.read_i16("grid.tile.x");
        tile.y = reader.read_i16("grid.tile.y");
        tile.value = reader.read_u8("grid.tile.value");
        if (tile.x < 0 || tile.y < 0 ||
            tile.x >= snapshot.grid_width || tile.y >= snapshot.grid_height)
        {
            throw std::runtime_error(
                "grid dirty tile is outside snapshot dimensions");
        }
        snapshot.grid_dirty_tiles.push_back(tile);
    }
}

// The tail (snapshot v19) every keyframe and delta ends with: the member
// count, then each member's number, awake flag, random state, tick count,
// living count and grid block, in index order.
void serialize_member_tail(std::vector<std::uint8_t>& buffer,
                           const std::vector<og::sim::MemberSnapshot>& members)
{
    if (members.size() > kMaxMemberSnapshotCount)
    {
        throw std::runtime_error(
            "snapshot serialization: more mission levels than a mission holds");
    }
    append_u8(buffer, static_cast<std::uint8_t>(members.size()));
    for (const og::sim::MemberSnapshot& member : members)
    {
        append_i16(buffer, member.level_id);
        append_bool(buffer, member.awake);
        append_u32(buffer, member.rng_state);
        append_u32(buffer, member.level_tick_count);
        append_i32(buffer, member.living_count);
        serialize_grid_state(buffer, member);
    }
}

void deserialize_member_tail(ByteReader& reader,
                             std::vector<og::sim::MemberSnapshot>& members)
{
    const std::uint8_t count = reader.read_u8("tail.member_count");
    if (count > kMaxMemberSnapshotCount)
    {
        throw std::runtime_error(
            "tail member count exceeds the levels a mission holds");
    }
    members.assign(count, og::sim::MemberSnapshot{});
    for (og::sim::MemberSnapshot& member : members)
    {
        member.level_id = reader.read_i16("tail.level_id");
        member.awake = reader.read_bool("tail.awake");
        member.rng_state = reader.read_u32("tail.rng_state");
        member.level_tick_count = reader.read_u32("tail.level_tick_count");
        member.living_count = reader.read_i32("tail.living_count");
        deserialize_grid_state(reader, member);
    }
}

void serialize_guy_snapshots(std::vector<std::uint8_t>& buffer,
                             const std::vector<og::sim::GuySnapshot>& snapshots)
{
    if (snapshots.size() > std::numeric_limits<std::uint32_t>::max())
    {
        throw std::runtime_error("snapshot serialization: too many guy snapshots");
    }

    append_u32(buffer, static_cast<std::uint32_t>(snapshots.size()));
    for (const auto& snapshot : snapshots)
        serialize_guy_snapshot(buffer, snapshot);
}

void deserialize_guy_snapshots(ByteReader& reader,
                               std::vector<og::sim::GuySnapshot>& snapshots)
{
    const std::uint32_t count =
        read_bounded_count(reader, "guy_snapshot_count",
                           kMaxGuySnapshotCount, "guy snapshot count");
    snapshots.clear();
    snapshots.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i)
        snapshots.push_back(deserialize_guy_snapshot(reader));
}

// guy_id + entity_id + flags + both dirty words: the widest record header.
constexpr std::size_t kEntityRecordHeaderMaxBytes =
    2 * sizeof(std::uint32_t) + 1 + 2 * sizeof(std::uint64_t);
constexpr std::size_t kEntityRecordScratchBytes =
    kEntityRecordHeaderMaxBytes + kEntityFieldWirePlan.all_fields_bytes;
constexpr std::size_t kKeyframeEntityRecordBytes =
    2 * sizeof(std::uint32_t) + kEntityFieldWirePlan.all_fields_bytes;

// Records are composed in a stack scratch buffer and appended with one copy:
// the per-tick snapshot hash serializes every field of every entity, where
// byte-at-a-time appends dominated. Only the bytes written are appended.
void serialize_keyframe_entity(std::vector<std::uint8_t>& buffer,
                               const og::sim::EntitySnapshot& snapshot)
{
    std::array<std::uint8_t, kEntityRecordScratchBytes> scratch;
    std::uint8_t* out = scratch.data();
    out = write_u32_le(out, static_cast<std::uint32_t>(snapshot.guy_id));
    out = write_u32_le(out, snapshot.entity_id);
    out = write_entity_fields(out, snapshot, kAllEntityFieldsDirty.data());
    buffer.insert(buffer.end(), scratch.data(), out);
}

og::sim::EntitySnapshot deserialize_keyframe_entity(ByteReader& reader)
{
    og::sim::EntitySnapshot snapshot;
    snapshot.guy_id = reader.read_i32("entity.guy_id");
    snapshot.entity_id = reader.read_u32("entity.entity_id");
    snapshot.dirty_mask[0] = kAllEntityFieldsDirty[0];
    snapshot.dirty_mask[1] = kAllEntityFieldsDirty[1];
    deserialize_entity_fields(reader, snapshot, snapshot.dirty_mask);
    return snapshot;
}

std::size_t delta_entity_wire_size(const og::sim::EntitySnapshot& snapshot)
{
    std::size_t total = 2 * sizeof(std::uint32_t) + 1 + sizeof(std::uint64_t);
    if (snapshot.dirty_mask[1] != 0)
        total += sizeof(std::uint64_t);
    return total + entity_fields_wire_size(snapshot.dirty_mask);
}

void serialize_delta_entity(std::vector<std::uint8_t>& buffer,
                            const og::sim::EntitySnapshot& snapshot)
{
    std::array<std::uint8_t, kEntityRecordScratchBytes> scratch;
    std::uint8_t* out = scratch.data();
    out = write_u32_le(out, static_cast<std::uint32_t>(snapshot.guy_id));
    out = write_u32_le(out, snapshot.entity_id);

    std::uint8_t flags = 0;
    if (snapshot.dirty_mask[1] != 0)
        flags |= kDeltaEntityHasDirtyWord1Flag;
    *out++ = flags;
    out = write_u64_le(out, snapshot.dirty_mask[0]);
    if ((flags & kDeltaEntityHasDirtyWord1Flag) != 0)
        out = write_u64_le(out, snapshot.dirty_mask[1]);

    out = write_entity_fields(out, snapshot, snapshot.dirty_mask);
    buffer.insert(buffer.end(), scratch.data(), out);
}

og::sim::EntitySnapshot deserialize_delta_entity(ByteReader& reader)
{
    og::sim::EntitySnapshot snapshot;
    snapshot.guy_id = reader.read_i32("entity.guy_id");
    snapshot.entity_id = reader.read_u32("entity.entity_id");
    const std::uint8_t flags = reader.read_u8("entity.flags");
    if ((flags & ~kDeltaEntityHasDirtyWord1Flag) != 0)
    {
        throw std::runtime_error("delta payload: unknown entity flags");
    }

    snapshot.dirty_mask[0] = reader.read_u64("entity.dirty_mask0");
    snapshot.dirty_mask[1] =
        ((flags & kDeltaEntityHasDirtyWord1Flag) != 0)
            ? reader.read_u64("entity.dirty_mask1")
            : 0ULL;
    deserialize_entity_fields(reader, snapshot, snapshot.dirty_mask);
    return snapshot;
}

void serialize_keyframe_entity_list(std::vector<std::uint8_t>& buffer,
                                    const std::vector<og::sim::EntitySnapshot>& entities)
{
    if (entities.size() > std::numeric_limits<std::uint32_t>::max())
    {
        throw std::runtime_error("snapshot serialization: too many entities");
    }

    // Keyframe records are fixed size, so this is the exact final length.
    buffer.reserve(buffer.size() + sizeof(std::uint32_t) +
                   entities.size() * kKeyframeEntityRecordBytes);
    append_u32(buffer, static_cast<std::uint32_t>(entities.size()));
    for (const auto& entity : entities)
        serialize_keyframe_entity(buffer, entity);
}

void deserialize_keyframe_entity_list(ByteReader& reader,
                                      std::vector<og::sim::EntitySnapshot>& entities)
{
    const std::uint32_t count =
        read_bounded_count(reader, "entity_count",
                           kMaxEntitySnapshotCount, "entity count");
    entities.clear();
    entities.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i)
        entities.push_back(deserialize_keyframe_entity(reader));
}

void serialize_delta_entity_list(std::vector<std::uint8_t>& buffer,
                                 const std::vector<og::sim::EntitySnapshot>& entities)
{
    if (entities.size() > std::numeric_limits<std::uint32_t>::max())
    {
        throw std::runtime_error("delta serialization: too many entities");
    }

    std::size_t list_bytes = sizeof(std::uint32_t);
    for (const auto& entity : entities)
        list_bytes += delta_entity_wire_size(entity);
    buffer.reserve(buffer.size() + list_bytes);

    append_u32(buffer, static_cast<std::uint32_t>(entities.size()));
    for (const auto& entity : entities)
        serialize_delta_entity(buffer, entity);
}

void deserialize_delta_entity_list(ByteReader& reader,
                                   std::vector<og::sim::EntitySnapshot>& entities,
                                   std::vector<std::uint32_t>* removed_entity_ids = nullptr)
{
    const std::uint32_t count =
        read_bounded_count(reader, "delta_entity_count",
                           kMaxEntitySnapshotCount, "delta entity count");
    entities.clear();
    entities.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i)
    {
        og::sim::EntitySnapshot entity = deserialize_delta_entity(reader);
        if (removed_entity_ids != nullptr && entity_delta_is_removal(entity))
            removed_entity_ids->push_back(entity.entity_id);
        entities.push_back(std::move(entity));
    }
}

std::vector<std::uint8_t> compress_zlib_payload(const std::vector<std::uint8_t>& payload)
{
    if (payload.size() > std::numeric_limits<uLong>::max())
    {
        throw std::runtime_error("snapshot compression: payload exceeds zlib input size");
    }

    std::vector<std::uint8_t> compressed(compressBound(static_cast<uLong>(payload.size())));
    uLongf compressed_size = static_cast<uLongf>(compressed.size());
    const int rc = compress2(compressed.data(),
                             &compressed_size,
                             payload.data(),
                             static_cast<uLong>(payload.size()),
                             Z_DEFAULT_COMPRESSION);
    if (rc != Z_OK)
    {
        throw std::runtime_error("snapshot compression failed");
    }

    compressed.resize(static_cast<std::size_t>(compressed_size));
    return compressed;
}

std::vector<std::uint8_t> decompress_zlib_payload(const std::uint8_t* data,
                                                  std::size_t size)
{
    if (size > std::numeric_limits<uInt>::max())
    {
        throw std::runtime_error("snapshot decompression: payload exceeds zlib input size");
    }

    z_stream stream{};
    stream.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(data));
    stream.avail_in = static_cast<uInt>(size);

    const int init_rc = inflateInit(&stream);
    if (init_rc != Z_OK)
    {
        throw std::runtime_error("snapshot decompression setup failed");
    }

    std::vector<std::uint8_t> output;
    std::array<std::uint8_t, kZlibChunkSize> chunk{};
    int rc = Z_OK;
    do
    {
        stream.next_out = chunk.data();
        stream.avail_out = static_cast<uInt>(chunk.size());
        rc = inflate(&stream, Z_NO_FLUSH);
        if (rc != Z_OK && rc != Z_STREAM_END)
        {
            inflateEnd(&stream);
            throw std::runtime_error("snapshot decompression failed");
        }

        const std::size_t produced = chunk.size() - stream.avail_out;
        if (output.size() + produced > kMaxDecompressedPayloadBytes)
        {
            inflateEnd(&stream);
            throw std::runtime_error("snapshot decompression: payload exceeds maximum size");
        }
        output.insert(output.end(), chunk.begin(), chunk.begin() + static_cast<decltype(chunk)::difference_type>(produced));
    } while (rc != Z_STREAM_END);

    inflateEnd(&stream);
    return output;
}

// Growth hints only -- the payload's exact length comes from the blocks
// themselves. The scalar allowance covers the fixed world/respawn/mode/grid
// header blocks; the guy allowance covers a fixed record plus a short name.
constexpr std::size_t kSnapshotScalarBlockReserve = 1024;
constexpr std::size_t kGuySnapshotReserveBytes = 96;
constexpr std::size_t kGridDirtyTileWireBytes = 5;

std::size_t snapshot_payload_reserve_hint(const og::sim::WorldSnapshot& snapshot,
                                          std::size_t grid_bytes)
{
    return kSnapshotScalarBlockReserve + grid_bytes +
           snapshot.grid_dirty_tiles.size() * kGridDirtyTileWireBytes +
           snapshot.guy_snapshots.size() * kGuySnapshotReserveBytes +
           (snapshot.oblist.size() + snapshot.fxlist.size() +
            snapshot.weaplist.size()) *
               kKeyframeEntityRecordBytes +
           snapshot.removed_entity_ids.size() * sizeof(std::uint32_t);
}

std::vector<std::uint8_t> serialize_snapshot_payload(const og::sim::WorldSnapshot& snapshot)
{
    std::vector<std::uint8_t> payload;
    payload.reserve(snapshot_payload_reserve_hint(
        snapshot, snapshot.full_grid_data.size()));
    append_u8(payload, og::sim::kSnapshotFormatVersion);
    serialize_world_state(payload, snapshot, snapshot.snapshot_hash);
    serialize_grid_state(payload, snapshot);
    serialize_guy_snapshots(payload, snapshot.guy_snapshots);
    serialize_keyframe_entity_list(payload, snapshot.oblist);
    serialize_keyframe_entity_list(payload, snapshot.fxlist);
    serialize_keyframe_entity_list(payload, snapshot.weaplist);

    if (snapshot.removed_entity_ids.size() > std::numeric_limits<std::uint32_t>::max())
    {
        throw std::runtime_error("snapshot serialization: too many removed entities");
    }
    append_u32(payload, static_cast<std::uint32_t>(snapshot.removed_entity_ids.size()));
    for (std::uint32_t entity_id : snapshot.removed_entity_ids)
        append_u32(payload, entity_id);
    serialize_member_tail(payload, snapshot.members);

    return payload;
}

// The normalized grid is either fully materialized (dirty + full resend, no
// dirty tiles) or absent entirely, so it always satisfies the checks
// serialize_grid_state runs and the block is written straight out.
void serialize_hash_grid_block(std::vector<std::uint8_t>& buffer,
                               std::uint8_t width,
                               std::uint8_t height,
                               const std::uint8_t* data,
                               std::size_t size)
{
    const bool materialized =
        width != 0 && height != 0 && size == grid_cell_count(width, height);

    append_u8(buffer, width);
    append_u8(buffer, height);
    append_bool(buffer, materialized);
    append_bool(buffer, materialized);
    append_u32(buffer, materialized ? static_cast<std::uint32_t>(size) : 0U);
    if (materialized)
        append_bytes(buffer, data, size);
    append_u32(buffer, 0U);
}

// A level's grid as the hash sees it: the snapshot's own when it carries the
// whole grid, else the level's live grid when there is a level to read it
// from, else whatever the snapshot has (an incremental update hashes as no
// grid).
struct HashGridView
{
    std::uint8_t width = 0;
    std::uint8_t height = 0;
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
};

template <typename GridSnapshot>
HashGridView hash_grid_view(const GridSnapshot& snapshot, const GameWorld* level)
{
    if (!has_materialized_grid(snapshot) && level != nullptr && level->grid.valid())
    {
        return {level->grid.w, level->grid.h, level->grid.data.get(),
                static_cast<std::size_t>(level->grid.w) * level->grid.h};
    }
    return {snapshot.grid_width, snapshot.grid_height, snapshot.full_grid_data.data(),
            snapshot.full_grid_data.size()};
}

void serialize_hash_grid_block(std::vector<std::uint8_t>& buffer, const HashGridView& grid)
{
    serialize_hash_grid_block(buffer, grid.width, grid.height, grid.data, grid.size);
}

// The hash payload is the keyframe payload with the volatile parts
// normalized away: hash field zeroed, removed ids dropped, grid materialized
// from the world when the snapshot carries only an incremental update --
// the entry level's and, in the tail, every other level's from its own
// world. Emitted directly rather than through a normalized COPY of the
// snapshot -- the copy duplicated every entity vector on the per-tick
// capture path.
std::vector<std::uint8_t> serialize_snapshot_payload_for_hash(
    const og::sim::WorldSnapshot& snapshot,
    const GameWorld* world = nullptr)
{
    const HashGridView root_grid = hash_grid_view(snapshot, world);
    const std::vector<const GameWorld*> levels =
        (world != nullptr) ? og::mission::levels(*world)
                           : std::vector<const GameWorld*>{};

    std::vector<std::uint8_t> payload;
    payload.reserve(snapshot_payload_reserve_hint(snapshot, root_grid.size));
    append_u8(payload, og::sim::kSnapshotFormatVersion);
    serialize_world_state(payload, snapshot, 0U);
    serialize_hash_grid_block(payload, root_grid);
    serialize_guy_snapshots(payload, snapshot.guy_snapshots);
    serialize_keyframe_entity_list(payload, snapshot.oblist);
    serialize_keyframe_entity_list(payload, snapshot.fxlist);
    serialize_keyframe_entity_list(payload, snapshot.weaplist);
    append_u32(payload, 0U);
    append_u8(payload, static_cast<std::uint8_t>(snapshot.members.size()));
    for (std::size_t i = 0; i < snapshot.members.size(); ++i)
    {
        const og::sim::MemberSnapshot& member = snapshot.members[i];
        append_i16(payload, member.level_id);
        append_bool(payload, member.awake);
        append_u32(payload, member.rng_state);
        append_u32(payload, member.level_tick_count);
        append_i32(payload, member.living_count);
        serialize_hash_grid_block(
            payload, hash_grid_view(member, (i + 1 < levels.size()) ? levels[i + 1] : nullptr));
    }
    return payload;
}

// `payload_bytes`, when given, receives the size of the payload the hash is
// computed over.
std::uint32_t compute_snapshot_hash_impl(const og::sim::WorldSnapshot& snapshot,
                                         const GameWorld* world = nullptr,
                                         std::size_t* payload_bytes = nullptr)
{
    const std::vector<std::uint8_t> payload =
        serialize_snapshot_payload_for_hash(snapshot, world);
    if (payload.size() > std::numeric_limits<uInt>::max())
    {
        throw std::runtime_error("snapshot hash payload exceeds zlib input size");
    }
    if (payload_bytes != nullptr)
        *payload_bytes = payload.size();

    return static_cast<std::uint32_t>(
        crc32(0UL,
              reinterpret_cast<const Bytef*>(payload.data()),
              static_cast<uInt>(payload.size())));
}

og::sim::WorldSnapshot deserialize_snapshot_payload(const std::vector<std::uint8_t>& payload)
{
    ByteReader reader(payload.data(), payload.size(), "snapshot payload");
    const std::uint8_t format_version = reader.read_u8("snapshot.format_version");
    if (format_version != og::sim::kSnapshotFormatVersion)
    {
        throw std::runtime_error(
            "server snapshot format v" + std::to_string(format_version) +
            ", client supports v" +
            std::to_string(og::sim::kSnapshotFormatVersion) +
            " -- please update");
    }

    og::sim::WorldSnapshot snapshot;
    deserialize_world_state(reader, snapshot);
    deserialize_grid_state(reader, snapshot);
    deserialize_guy_snapshots(reader, snapshot.guy_snapshots);
    deserialize_keyframe_entity_list(reader, snapshot.oblist);
    deserialize_keyframe_entity_list(reader, snapshot.fxlist);
    deserialize_keyframe_entity_list(reader, snapshot.weaplist);

    const std::uint32_t removed_count =
        read_bounded_count(reader, "snapshot.removed_entity_count",
                           kMaxRemovedEntityCount, "removed entity count");
    snapshot.removed_entity_ids.clear();
    snapshot.removed_entity_ids.reserve(removed_count);
    for (std::uint32_t i = 0; i < removed_count; ++i)
        snapshot.removed_entity_ids.push_back(reader.read_u32("snapshot.removed_entity_id"));
    deserialize_member_tail(reader, snapshot.members);

    reader.finish("snapshot payload");
    return snapshot;
}

std::vector<std::uint8_t> serialize_delta_payload(const og::sim::WorldSnapshot& delta)
{
    std::vector<std::uint8_t> payload;
    // Growth hint for the scalar blocks; the entity lists reserve exactly.
    payload.reserve(kSnapshotScalarBlockReserve + delta.full_grid_data.size() +
                    delta.grid_dirty_tiles.size() * kGridDirtyTileWireBytes +
                    delta.guy_snapshots.size() * kGuySnapshotReserveBytes);
    append_u8(payload, og::sim::kSnapshotFormatVersion);
    serialize_world_state(payload, delta, delta.snapshot_hash);
    serialize_grid_state(payload, delta);
    serialize_guy_snapshots(payload, delta.guy_snapshots);
    serialize_delta_entity_list(payload, delta.oblist);
    serialize_delta_entity_list(payload, delta.fxlist);
    serialize_delta_entity_list(payload, delta.weaplist);
    serialize_member_tail(payload, delta.members);
    return payload;
}

og::sim::WorldSnapshot deserialize_delta_payload(const std::vector<std::uint8_t>& payload)
{
    ByteReader reader(payload.data(), payload.size(), "delta payload");
    const std::uint8_t format_version = reader.read_u8("delta.format_version");
    if (format_version != og::sim::kSnapshotFormatVersion)
    {
        throw std::runtime_error(
            "server snapshot format v" + std::to_string(format_version) +
            ", client supports v" +
            std::to_string(og::sim::kSnapshotFormatVersion) +
            " -- please update");
    }

    og::sim::WorldSnapshot delta;
    deserialize_world_state(reader, delta);
    deserialize_grid_state(reader, delta);
    deserialize_guy_snapshots(reader, delta.guy_snapshots);
    delta.removed_entity_ids.clear();
    deserialize_delta_entity_list(reader, delta.oblist, &delta.removed_entity_ids);
    deserialize_delta_entity_list(reader, delta.fxlist, &delta.removed_entity_ids);
    deserialize_delta_entity_list(reader, delta.weaplist, &delta.removed_entity_ids);
    deserialize_member_tail(reader, delta.members);
    reader.finish("delta payload");
    return delta;
}

bool erase_entity_snapshot(std::vector<og::sim::EntitySnapshot>& entities,
                           std::uint32_t entity_id,
                           og::sim::EntitySnapshot* extracted = nullptr)
{
    const auto it = std::find_if(
        entities.begin(), entities.end(),
        [entity_id](const og::sim::EntitySnapshot& snapshot) {
            return snapshot.entity_id == entity_id;
        });
    if (it == entities.end())
        return false;

    if (extracted != nullptr)
        *extracted = *it;
    entities.erase(it);
    return true;
}

og::sim::EntitySnapshot* find_entity_snapshot_mutable(
    std::vector<og::sim::EntitySnapshot>& entities,
    std::uint32_t entity_id)
{
    const auto it = std::find_if(
        entities.begin(), entities.end(),
        [entity_id](const og::sim::EntitySnapshot& snapshot) {
            return snapshot.entity_id == entity_id;
        });
    return it == entities.end() ? nullptr : &*it;
}

void apply_delta_entity_list(std::vector<og::sim::EntitySnapshot>& target,
                             std::vector<og::sim::EntitySnapshot>& list_a,
                             std::vector<og::sim::EntitySnapshot>& list_b,
                             const std::vector<og::sim::EntitySnapshot>& delta_entities,
                             std::vector<std::uint32_t>& removed_entity_ids)
{
    // Upper bound on the entities this pass can append to `target`, so the
    // push_backs below never reallocate mid-loop.
    target.reserve(target.size() + delta_entities.size());

    for (const auto& delta_entity : delta_entities)
    {
        if (entity_delta_is_removal(delta_entity))
        {
            (void)erase_entity_snapshot(target, delta_entity.entity_id);
            (void)erase_entity_snapshot(list_a, delta_entity.entity_id);
            (void)erase_entity_snapshot(list_b, delta_entity.entity_id);
            if (std::find(removed_entity_ids.begin(), removed_entity_ids.end(),
                          delta_entity.entity_id) == removed_entity_ids.end())
            {
                removed_entity_ids.push_back(delta_entity.entity_id);
            }
            continue;
        }

        og::sim::EntitySnapshot* baseline_entity =
            find_entity_snapshot_mutable(target, delta_entity.entity_id);
        if (baseline_entity == nullptr)
        {
            og::sim::EntitySnapshot extracted;
            if (erase_entity_snapshot(list_a, delta_entity.entity_id, &extracted) ||
                erase_entity_snapshot(list_b, delta_entity.entity_id, &extracted))
            {
                target.push_back(extracted);
            }
            else
            {
                og::sim::EntitySnapshot created;
                created.entity_id = delta_entity.entity_id;
                target.push_back(created);
            }

            baseline_entity = &target.back();
        }

        baseline_entity->guy_id = delta_entity.guy_id;
        apply_entity_delta_fields(*baseline_entity, delta_entity);
        baseline_entity->dirty_mask[0] = 0;
        baseline_entity->dirty_mask[1] = 0;
    }
}

void reorder_entity_snapshots(
    std::vector<og::sim::EntitySnapshot>& entities,
    const std::vector<og::sim::EntitySnapshot>& ordered_entities)
{
    if (entities.size() <= 1)
        return;

    std::vector<og::sim::EntitySnapshot> reordered;
    reordered.reserve(entities.size());

    for (const auto& ordered : ordered_entities)
    {
        if (entity_delta_is_removal(ordered))
            continue;

        og::sim::EntitySnapshot extracted;
        if (erase_entity_snapshot(entities, ordered.entity_id, &extracted))
            reordered.push_back(std::move(extracted));
    }

    for (auto& entity : entities)
        reordered.push_back(std::move(entity));
    entities = std::move(reordered);
}

class ApplyingSnapshotGuard
{
public:
    explicit ApplyingSnapshotGuard(GameWorld& world)
        : world_(world)
        , prev_(world.applying_snapshot_)
    {
        world_.applying_snapshot_ = true;
    }

    ~ApplyingSnapshotGuard()
    {
        world_.applying_snapshot_ = prev_;
    }

    ApplyingSnapshotGuard(const ApplyingSnapshotGuard&) = delete;
    ApplyingSnapshotGuard& operator=(const ApplyingSnapshotGuard&) = delete;

private:
    GameWorld& world_;
    bool prev_ = false;
};

og::sim::GuySnapshot capture_guy_snapshot(const guy& source)
{
    og::sim::GuySnapshot snapshot;
    snapshot.guy_id = source.id;
    snapshot.name = source.name;
    snapshot.family = source.family;
    snapshot.strength = source.strength;
    snapshot.dexterity = source.dexterity;
    snapshot.constitution = source.constitution;
    snapshot.intelligence = source.intelligence;
    snapshot.armor = source.armor;
    snapshot.exp = source.exp;
    snapshot.kills = source.kills;
    snapshot.level_kills = source.level_kills;
    snapshot.total_damage = source.total_damage;
    snapshot.total_hits = source.total_hits;
    snapshot.total_shots = source.total_shots;
    snapshot.teamnum = source.teamnum;
    snapshot.scen_damage = source.scen_damage;
    snapshot.scen_kills = source.scen_kills;
    snapshot.scen_damage_taken = source.scen_damage_taken;
    snapshot.scen_min_hp = source.scen_min_hp;
    snapshot.scen_shots = source.scen_shots;
    snapshot.scen_hits = source.scen_hits;
    snapshot.level = source.level;
    snapshot.owner_player_index = source.owner_player_index;
    snapshot.owner_save_slot = source.owner_save_slot;
    snapshot.belt = source.belt;
    return snapshot;
}

void apply_guy_snapshot(guy& target, const og::sim::GuySnapshot& snapshot)
{
    target.id = snapshot.guy_id;
    target.name = snapshot.name;
    target.family = snapshot.family;
    target.strength = snapshot.strength;
    target.dexterity = snapshot.dexterity;
    target.constitution = snapshot.constitution;
    target.intelligence = snapshot.intelligence;
    target.armor = snapshot.armor;
    target.exp = snapshot.exp;
    target.kills = snapshot.kills;
    target.level_kills = snapshot.level_kills;
    target.total_damage = snapshot.total_damage;
    target.total_hits = snapshot.total_hits;
    target.total_shots = snapshot.total_shots;
    target.teamnum = snapshot.teamnum;
    target.scen_damage = snapshot.scen_damage;
    target.scen_kills = snapshot.scen_kills;
    target.scen_damage_taken = snapshot.scen_damage_taken;
    target.scen_min_hp = snapshot.scen_min_hp;
    target.scen_shots = snapshot.scen_shots;
    target.scen_hits = snapshot.scen_hits;
    target.level = snapshot.level;
    target.owner_player_index = snapshot.owner_player_index;
    target.owner_save_slot = snapshot.owner_save_slot;
    target.belt = snapshot.belt;
}

// One level's records of a snapshot, one list per kind, in record order.
struct LevelRecords
{
    std::vector<const og::sim::EntitySnapshot*> ob;
    std::vector<const og::sim::EntitySnapshot*> fx;
    std::vector<const og::sim::EntitySnapshot*> weap;
};

// Sorts the records of one kind into the levels they name and indexes them by
// id. A record that names a level the mission does not have is dropped: it is
// in neither, so the entity is in no level of the mirror.
void partition_entity_records(const std::vector<og::sim::EntitySnapshot>& snapshots,
                              std::vector<const og::sim::EntitySnapshot*> LevelRecords::*kind,
                              std::vector<LevelRecords>& levels,
                              EntitySnapshotLookup& lookup)
{
    lookup.clear();
    lookup.reserve(snapshots.size());
    for (const auto& snapshot : snapshots)
    {
        if (snapshot.level_index >= levels.size())
        {
            LogError("apply_snapshot: entity {} names level {} of a mission of {}\n",
                     snapshot.entity_id, static_cast<int>(snapshot.level_index),
                     levels.size());
            continue;
        }
        (levels[snapshot.level_index].*kind).push_back(&snapshot);
        lookup[snapshot.entity_id] = &snapshot;
    }
}

template <typename EntityList>
void clear_entity_guy_links(EntityList& entities)
{
    for (const auto& entry : entities)
    {
        if (entry != nullptr)
            entry->clear_myguy();
    }
}

// Removes from one list of a level every entity with no record of that kind
// naming that level.
template <typename EntityList>
void remove_missing_entities(GameWorld& world,
                             EntityList& entities,
                             const EntitySnapshotLookup& snapshots,
                             std::uint8_t level_index)
{
    for (auto it = entities.begin(); it != entities.end();)
    {
        walker* const entity = it->get();
        if (entity == nullptr)
        {
            it = entities.erase(it);
            continue;
        }

        if (const auto found = snapshots.find(entity->entity_id());
            found != snapshots.end() && found->second->level_index == level_index)
        {
            ++it;
            continue;
        }

        // Dormant (delayed-spawn) walkers are EXCLUDED from snapshot capture
        // by design, so their absence from a snapshot is expected — never
        // reconcile them away. This keeps them alive through the local
        // transport shadow's seed apply (server world) and through replay
        // playback's initial-snapshot apply; the moment the authoritative
        // side wakes one, it appears in snapshots and rule two in
        // apply_entity_snapshot_fields wakes the mirror's copy.
        if (entity->dormant())
        {
            ++it;
            continue;
        }

        if (world.myobmap != nullptr)
            world.myobmap->remove(entity);
        it = entities.erase(it);
    }
}

void apply_entity_snapshot_fields(GameWorld& world,
                                  walker& entity,
                                  const og::sim::EntitySnapshot& snapshot,
                                  bool reconfigure)
{
    if (world.myobmap != nullptr)
        world.myobmap->remove(&entity);

    if (reconfigure)
    {
        if (world.entity_configurator != nullptr)
        {
            const PixieData* data = world.configure_existing_entity(
                entity, snapshot.order, snapshot.family);
            if (data == nullptr)
            {
                LogError("apply_snapshot: failed to configure entity {} ({}, {})\n",
                         snapshot.entity_id, static_cast<int>(snapshot.order),
                         static_cast<int>(snapshot.family));
            }
            else
            {
                // The configurator only updates sim tables (loader::set_walker:
                // act type, animation table, derived stats); it hands the new
                // family's art back for the caller to install. Without this the
                // mirror keeps the OLD family's bitmap and frame count while the
                // wire fields below stamp on the NEW family's sizex/sizey — the
                // stride mismatch that garbles every grown slime (small -> medium
                // -> big all reuse one entity_id via walker::transform_to), and a
                // heap over-read once the new rectangle is larger than the stale
                // buffer. walker::transform_to does exactly this on the
                // authoritative side; the snapshot-apply path owes the same call.
                entity.set_data(*data);
            }
        }
        world.set_entity_derived_stats(&entity, snapshot.order, snapshot.family);
    }

    entity.clear_myguy();
    entity.set_foe(nullptr);
    entity.set_leader(nullptr);
    entity.set_owner(nullptr);
    entity.set_collide_ob(nullptr);
    entity.path_to_foe.clear();
    // NO damage_numbers.clear() here. The mirror never ticks the sim, so its
    // only writer is apply_damage_number_events(); clearing on every applied
    // snapshot (this runs for EVERY entity of EVERY snapshot) is what killed
    // the 2013 floating-number overlay on every client from #106 onward.
    // Entity ids are monotonic (game_world.cpp), so a re-used id cannot
    // inherit a stale list, and the render prunes dead owners
    // (walker_draw.cpp DamageNumberRenderContext::prune_dead_owners).

    // Every wire byte is a family: the field is one unsigned byte (0..255), the
    // registries' capacity is NUM_FAMILY_SLOTS == 256 and loader_slot()
    // addresses all of it, so no byte needs a clamp (the static_assert below is
    // the clamp: shrink the registries below a byte and this stops compiling
    // until a runtime range check is put back, as the respawn entry's family
    // read does). The field was a signed byte until #443, so a class pack's
    // family at 128..255 arrived negative and was clamped to family 0, and
    // before that the clamp stopped at NUM_FAMILIES and stamped every
    // `wire_id: auto` family (from 21 up, packs.cpp AutoWireIds) down to 0:
    // either way the mirror's re-captured snapshot disagreed with the
    // authority's on that byte forever (a per-tick hash strike no keyframe
    // could heal) and update_existing_entities re-ran the full reconfigure
    // every tick. The soccer ball (modes:ball, Order::FX, auto id 21) was the
    // first shipped entity to hit the second.
    static_assert(NUM_FAMILY_SLOTS > 255,
                  "a wire family byte must always index a real slot");
    const std::uint8_t safe_family = snapshot.family;
    entity.set_order_family(snapshot.order, safe_family);
    entity.set_snapshot_position(snapshot.xpos, snapshot.ypos,
                                 snapshot.worldx, snapshot.worldy);
    entity.set_worldz(snapshot.worldz);
    entity.set_sizex(snapshot.sizex);
    entity.set_sizey(snapshot.sizey);
    // spawn_x/spawn_y use -1/-1 as the "never recorded" sentinel; collapse any
    // wire value with a negative half to the full sentinel so a crafted
    // snapshot cannot invent a partially-set spawn point. spawn_level is uint8
    // (>= 0) and kept as it came, like the respawn entry's level byte: every
    // reader asks og::mission::level_at, and the respawn fire path
    // re-validates the spot anyway.
    std::int16_t safe_spawn_x = snapshot.spawn_x;
    std::int16_t safe_spawn_y = snapshot.spawn_y;
    if (safe_spawn_x < 0 || safe_spawn_y < 0)
    {
        safe_spawn_x = -1;
        safe_spawn_y = -1;
    }
    entity.set_spawn_x(safe_spawn_x);
    entity.set_spawn_y(safe_spawn_y);
    entity.set_spawn_level(snapshot.spawn_level);
    // possess_link applies as is (a stale id finds nothing); a HIDDEN flip
    // goes through set_hidden so the mirror's collision table follows it.
    entity.set_possess_link(snapshot.possess_link);
    entity.set_possess_ticks(snapshot.possess_ticks);
    entity.set_special_rest_left(snapshot.special_rest_left);
    entity.set_special_rest_slot(snapshot.special_rest_slot);
    const bool snapshot_hidden = (snapshot.kit_state & KIT_HIDDEN) != 0;
    if (snapshot_hidden != entity.hidden())
        entity.set_hidden(snapshot_hidden);
    entity.set_kit_state(snapshot.kit_state);
    // A walker present in a snapshot is by construction awake (capture
    // excludes dormant walkers): clear dormancy so a mirror whose own level
    // load created the same delayed walker reveals it when the authoritative
    // side wakes it.
    if (entity.dormant())
        entity.set_dormant(false);
    entity.set_team_num(snapshot.team_num);
    entity.set_real_team_num(snapshot.real_team_num);
    entity.set_user(snapshot.user);
    entity.set_dead(snapshot.dead);
    entity.set_death_called(snapshot.death_called);
    entity.set_invulnerable_left(snapshot.invulnerable_left);
    entity.set_invisibility_left(snapshot.invisibility_left);
    entity.set_flight_left(snapshot.flight_left);
    entity.set_bonus_rounds(snapshot.bonus_rounds);
    entity.set_lastx(snapshot.lastx);
    entity.set_lasty(snapshot.lasty);
    entity.set_vz(snapshot.vz);
    entity.set_stepsize(snapshot.stepsize);
    entity.set_normal_stepsize(snapshot.normal_stepsize);
    entity.set_curdir(snapshot.curdir);
    entity.set_enddir(snapshot.enddir);
    entity.set_damage(snapshot.damage);
    entity.set_fire_frequency(snapshot.fire_frequency);
    entity.set_busy(snapshot.busy);
    entity.set_current_weapon(snapshot.current_weapon);
    entity.set_default_weapon(snapshot.default_weapon);
    entity.set_attack_lunge(snapshot.attack_lunge);
    entity.set_attack_lunge_angle(snapshot.attack_lunge_angle);
    entity.set_hit_recoil(snapshot.hit_recoil);
    entity.set_hit_recoil_angle(snapshot.hit_recoil_angle);
    entity.set_last_hitpoints(snapshot.last_hitpoints);
    entity.set_action(snapshot.action);
    entity.set_act_type_state(snapshot.act_type);
    entity.set_old_act_type(snapshot.old_act_type);
    entity.set_ani_type(snapshot.ani_type);
    entity.set_cycle(snapshot.cycle);
    entity.set_drawcycle(snapshot.drawcycle);
    // Clamp wire-supplied current_special: it indexes per-special arrays
    // (special names/costs, NUM_SPECIALS wide) at several use sites.
    int safe_current_special = static_cast<int>(snapshot.current_special);
    if (safe_current_special < 0 || safe_current_special >= NUM_SPECIALS)
        safe_current_special = 0;
    entity.set_current_special(static_cast<std::int8_t>(safe_current_special));
    entity.set_ignore(snapshot.ignore);
    entity.set_in_act(snapshot.in_act != 0);
    entity.set_shifter_down(snapshot.shifter_down);
    entity.set_yo_delay(snapshot.yo_delay);
    entity.set_skip_exit(snapshot.skip_exit);
    entity.set_outline(snapshot.outline);
    entity.set_hurt_flash(snapshot.hurt_flash != 0);
    entity.set_lifetime(snapshot.lifetime);
    entity.set_speed_bonus(snapshot.speed_bonus);
    entity.set_speed_bonus_left(snapshot.speed_bonus_left);
    entity.set_charm_left(snapshot.charm_left);
    entity.set_weapons_left(snapshot.weapons_left);
    entity.set_keys(snapshot.keys);
    entity.set_view_all(snapshot.view_all);
    entity.set_lineofsight(snapshot.lineofsight);
    entity.set_path_check_counter(snapshot.path_check_counter);
    entity.set_regen_delay(snapshot.regen_delay);
    entity.set_foe_id(snapshot.foe_id);
    entity.set_leader_id(snapshot.leader_id);
    entity.set_owner_id(snapshot.owner_id);
    entity.set_collide_ob_id(snapshot.collide_ob_id);

    if (statistics* const stats = entity.stats(); stats != nullptr)
    {
        stats->set_controller(nullptr);
        stats->set_hitpoints(snapshot.hitpoints);
        stats->set_max_hitpoints(snapshot.max_hitpoints);
        stats->set_magicpoints(snapshot.magicpoints);
        stats->set_max_magicpoints(snapshot.max_magicpoints);
        stats->set_max_heal_delay(snapshot.max_heal_delay);
        stats->set_current_heal_delay(snapshot.current_heal_delay);
        stats->set_max_magic_delay(snapshot.max_magic_delay);
        stats->set_current_magic_delay(snapshot.current_magic_delay);
        stats->set_magic_per_round(snapshot.magic_per_round);
        stats->set_heal_per_round(snapshot.heal_per_round);
        stats->set_armor(snapshot.armor);
        stats->set_level(snapshot.level);
        stats->set_bit_flags(snapshot.bit_flags);
        stats->set_delete_me(snapshot.delete_me);
        stats->set_frozen_delay(snapshot.frozen_delay);
        stats->set_weapon_cost(snapshot.weapon_cost);
        for (int i = 0; i < NUM_SPECIALS; ++i)
            stats->set_special_cost(i, snapshot.special_cost[i]);
        stats->set_old_order(snapshot.old_order);
        stats->set_old_family(snapshot.old_family);
        stats->set_last_distance(snapshot.last_distance);
        stats->set_current_distance(snapshot.current_distance);
        stats->set_controller_id(snapshot.controller_id);
        stats->commands.clear();
    }

    if (auto* weapon = dynamic_cast<weap*>(&entity); weapon != nullptr)
        weapon->set_do_bounce(snapshot.do_bounce);

    entity.set_direct_frame(snapshot.frame);
}

template <typename EntityList>
void update_existing_entities(GameWorld& world,
                              EntityList& entities,
                              const EntitySnapshotLookup& snapshots)
{
    for (const auto& entry : entities)
    {
        walker* const entity = entry.get();
        if (entity == nullptr)
            continue;

        const auto snapshot_it = snapshots.find(entity->entity_id());
        if (snapshot_it == snapshots.end() || snapshot_it->second == nullptr)
            continue;

        const og::sim::EntitySnapshot& snapshot = *snapshot_it->second;
        const bool reconfigure =
            entity->order() != snapshot.order || entity->family() != snapshot.family;
        apply_entity_snapshot_fields(world, *entity, snapshot, reconfigure);
    }
}

// Creates in `world` (one level of the mission, run under its scope) every
// entity of its records that no level of the mission holds. The record's own
// level is asked first: it normally holds the entity, and a hit there asks no
// other level.
template <typename EntityList>
void create_missing_entities(GameWorld& world,
                             EntityList& preferred_list,
                             const std::vector<const og::sim::EntitySnapshot*>& records)
{
    for (const og::sim::EntitySnapshot* record : records)
    {
        const og::sim::EntitySnapshot& snapshot = *record;
        if (world.find_in_index(snapshot.entity_id) != nullptr ||
            og::mission::find_by_id(world, snapshot.entity_id) != nullptr)
            continue;

        if (!world.entity_factory)
        {
            LogError("apply_snapshot: entity_factory unavailable for entity {}\n",
                     snapshot.entity_id);
            return;
        }

        auto created = world.entity_factory(snapshot.order, snapshot.family);
        if (!created)
        {
            LogError("apply_snapshot: failed to create entity {} ({}, {})\n",
                     snapshot.entity_id, static_cast<int>(snapshot.order),
                     static_cast<int>(snapshot.family));
            continue;
        }

        walker* const raw = created.get();
        raw->set_snapshot_entity_id(snapshot.entity_id);
        if (world.entity_configurator != nullptr)
            (void)world.configure_existing_entity(*raw, snapshot.order, snapshot.family);
        world.set_entity_derived_stats(raw, snapshot.order, snapshot.family);
        apply_entity_snapshot_fields(world, *raw, snapshot, false);
        preferred_list.push_back(std::move(created));
    }
}

template <typename EntityList>
void append_entities_to_index(EntityList& entities,
                              std::unordered_map<std::uint32_t, walker*>& index)
{
    for (const auto& entry : entities)
    {
        walker* const entity = entry.get();
        if (entity == nullptr || entity->entity_id() == 0)
            continue;
        index[entity->entity_id()] = entity;
    }
}

void resolve_cross_references(GameWorld& world,
                              const std::unordered_map<std::uint32_t, walker*>& index)
{
    auto resolve_entity = [&index](walker& entity) {
        const auto lookup = [&index](std::uint32_t entity_id) -> walker* {
            const auto it = index.find(entity_id);
            return (it == index.end()) ? nullptr : it->second;
        };

        entity.set_foe(lookup(entity.foe_id()));
        entity.set_leader(lookup(entity.leader_id()));
        entity.set_owner(lookup(entity.owner_id()));
        entity.set_collide_ob(lookup(entity.collide_ob_id()));

        if (statistics* const stats = entity.stats(); stats != nullptr)
            stats->set_controller(lookup(stats->controller_id()));
    };

    for (const auto& entry : world.oblist)
        if (entry != nullptr)
            resolve_entity(*entry);
    for (const auto& entry : world.fxlist)
        if (entry != nullptr)
            resolve_entity(*entry);
    for (const auto& entry : world.weaplist)
        if (entry != nullptr)
            resolve_entity(*entry);
}

// Binds the guys of the snapshot to the entities of every level of the
// mission; a guy shared by several entities is owned by the first.
void rebind_guys(GameWorld& world,
                 const EntitySnapshotLookup& ob_snapshots,
                 const EntitySnapshotLookup& fx_snapshots,
                 const EntitySnapshotLookup& weap_snapshots,
                 GuyStorage& guy_storage,
                 const GuyLookup& guy_lookup)
{
    std::unordered_set<std::int32_t> claimed_ids;

    auto bind_list = [&](auto& entities, const EntitySnapshotLookup& snapshots) {
        for (const auto& entry : entities)
        {
            walker* const entity = entry.get();
            if (entity == nullptr)
                continue;

            const auto snapshot_it = snapshots.find(entity->entity_id());
            if (snapshot_it == snapshots.end() || snapshot_it->second == nullptr)
                continue;

            const std::int32_t guy_id = snapshot_it->second->guy_id;
            if (guy_id == og::sim::kNoGuyId)
                continue;

            const auto guy_it = guy_lookup.find(guy_id);
            if (guy_it == guy_lookup.end())
            {
                LogError("apply_snapshot: missing guy {} for entity {}\n",
                         guy_id, entity->entity_id());
                continue;
            }

            if (claimed_ids.insert(guy_id).second)
            {
                // guy_storage and guy_lookup are filled together with the
                // same keys, every stored guy is a fresh make_unique, and
                // claimed_ids lets each id move out exactly once.
                entity->set_owned_myguy(std::move(guy_storage.at(guy_id)));
            }
            else
            {
                entity->set_myguy_view(guy_it->second);
            }
        }
    };

    for (int index = 0; index < og::mission::level_count(world); ++index)
    {
        GameWorld& level = *og::mission::level_at(world, index);
        bind_list(level.oblist, ob_snapshots);
        bind_list(level.fxlist, fx_snapshots);
        bind_list(level.weaplist, weap_snapshots);
    }
}

void rebuild_obmap(GameWorld& world)
{
    if (world.myobmap == nullptr)
        return;

    auto readd_list = [&world](const auto& entities) {
        for (const auto& entry : entities)
        {
            if (entry == nullptr)
                continue;
            // Dormant (delayed-spawn) walkers survive reconciliation (see
            // remove_missing_entities) but must stay OUT of the collision
            // map until they wake: re-adding them here made not-yet-spawned
            // foes collidable in every apply_snapshot-seeded world (the
            // local transport shadow's server seed, mirrors, replays) —
            // walking into their spawn cell triggered melee against an
            // invisible body. set_dormant(false) re-registers them on wake.
            if (!entry->ignore() && !entry->dead() && !entry->dormant() && !entry->hidden())
                world.myobmap->add(entry.get(), entry->xpos(), entry->ypos());
            else
                world.myobmap->remove(entry.get());
        }
    };

    readd_list(world.oblist);
    readd_list(world.fxlist);
    readd_list(world.weaplist);
}

// Returns false when a full-grid resend had to be REJECTED (size mismatch):
// the target world is running a different map than the snapshot's sender —
// the unrecoverable desync shape. Callers use the signal to bound retries
// instead of rubber-banding forever.
template <typename GridSnapshot>
bool apply_grid_snapshot(GameWorld& world, const GridSnapshot& snapshot)
{
    if (!world.grid.valid())
        return true;

    const std::size_t grid_size =
        static_cast<std::size_t>(world.grid.w) * world.grid.h;

    bool grid_applied = true; world.reach_maps.note_terrain();  // og::reach: new terrain
    if (snapshot.grid_full_resend)
    {
        if (snapshot.full_grid_data.size() != grid_size)
        {
            LogError("apply_snapshot: full grid size mismatch (got {}, expected {})\n",
                     snapshot.full_grid_data.size(), grid_size);
            grid_applied = false;
        }
        else
        {
            std::copy(snapshot.full_grid_data.begin(),
                      snapshot.full_grid_data.end(),
                      world.grid.data.get());
        }
    }

    for (const auto& tile : snapshot.grid_dirty_tiles)
    {
        if (tile.x < 0 || tile.y < 0 ||
            tile.x >= world.grid.w || tile.y >= world.grid.h)
        {
            continue;
        }

        const std::size_t grid_index =
            static_cast<std::size_t>(tile.y) * world.grid.w + static_cast<std::size_t>(tile.x);
        world.grid.data[grid_index] = tile.value;
    }
    return grid_applied;
}

template <typename GridSnapshot>
void apply_delta_grid(GridSnapshot& baseline, const GridSnapshot& delta)
{
    baseline.grid_width = delta.grid_width;
    baseline.grid_height = delta.grid_height;

    if (baseline.grid_width == 0 || baseline.grid_height == 0)
    {
        baseline.grid_dirty = false;
        baseline.grid_full_resend = false;
        baseline.full_grid_data.clear();
        baseline.grid_dirty_tiles.clear();
        return;
    }

    if (delta.grid_full_resend)
        baseline.full_grid_data = delta.full_grid_data;

    if (!has_materialized_grid(baseline))
    {
        baseline.grid_dirty = delta.grid_dirty;
        baseline.grid_full_resend = delta.grid_full_resend;
        baseline.full_grid_data = delta.full_grid_data;
        baseline.grid_dirty_tiles = delta.grid_dirty_tiles;
        return;
    }

    for (const auto& tile : delta.grid_dirty_tiles)
    {
        if (tile.x < 0 || tile.y < 0 ||
            tile.x >= baseline.grid_width || tile.y >= baseline.grid_height)
        {
            continue;
        }

        const std::size_t grid_index =
            static_cast<std::size_t>(tile.y) * baseline.grid_width + static_cast<std::size_t>(tile.x);
        baseline.full_grid_data[grid_index] = tile.value;
    }

    normalize_materialized_grid(baseline);
}

template <typename EntityList>
void reorder_entity_list(EntityList& entities,
                         const std::vector<const og::sim::EntitySnapshot*>& records)
{
    EntityStorage detached;
    entities.splice_into(detached);

    if (detached.empty())
        return;

    std::unordered_map<std::uint32_t, EntityStorage::iterator> by_id;
    by_id.reserve(detached.size());
    for (auto it = detached.begin(); it != detached.end(); ++it)
    {
        if (*it != nullptr)
            by_id[(*it)->entity_id()] = it;
    }

    EntityStorage ordered;
    for (const og::sim::EntitySnapshot* record : records)
    {
        const auto found = by_id.find(record->entity_id);
        if (found == by_id.end())
            continue;
        ordered.splice(ordered.end(), detached, found->second);
    }

    ordered.splice(ordered.end(), detached);
    entities.splice(entities.end(), ordered);
}

void clear_entity_dirty_masks(GameWorld& world)
{
    auto clear_list = [](const auto& entities) {
        for (const auto& entry : entities)
        {
            if (entry != nullptr)
                entry->clear_dirty();
        }
    };

    clear_list(world.oblist);
    clear_list(world.fxlist);
    clear_list(world.weaplist);
}

// A level's tick count from a snapshot. A MID-level snapshot claims the
// level-change latch so the restored counter survives the next tick
// (set_level_tick_count's contract). A level-START seed (tick 0 — the
// transport-shadow installs seed the authoritative world this way) must
// instead leave the latch armed: the world's first tick still owes the level
// on_load dispatch, and a tick-0 counter has nothing to protect from the
// latch's zeroing.
void apply_level_tick_count(GameWorld& level, std::uint32_t level_tick_count)
{
    if (level_tick_count > 0)
        level.set_level_tick_count(level_tick_count);
    else
        level.reset_level_progress();
}

// Does the snapshot describe the mirror's mission: the same number of levels,
// each other level with the same number and grid size, in the same order?
bool snapshot_fits_mission(GameWorld& world, const og::sim::WorldSnapshot& snapshot)
{
    if (snapshot.members.size() + 1 !=
        static_cast<std::size_t>(og::mission::level_count(world)))
        return false;
    for (std::size_t i = 0; i < snapshot.members.size(); ++i)
    {
        const og::sim::MemberSnapshot& member = snapshot.members[i];
        const GameWorld& level = *og::mission::level_at(world, static_cast<int>(i + 1));
        if (member.level_id != level.id || member.grid_width != level.grid.w ||
            member.grid_height != level.grid.h)
            return false;
    }
    return true;
}

// A walker whose record names another level of the mission than the one that
// holds it moves there first, to the record's spot exactly: the same object
// with the same id, no landing search, no removal logged, and nothing moved
// with it (og::mission::move_exactly: a possessed host's hidden rider goes
// where its own record says, which may be the level it is in). Its fields are
// written after, by the update. A lone world has no other level.
void move_walkers_to_their_levels(GameWorld& world, const EntitySnapshotLookup& ob_snapshots)
{
    const int level_count = og::mission::level_count(world);
    if (level_count == 1)
        return;
    std::vector<std::pair<walker*, const og::sim::EntitySnapshot*>> moves;
    for (int index = 0; index < level_count; ++index)
    {
        for (const auto& entry : og::mission::level_at(world, index)->oblist)
        {
            const auto found = entry != nullptr ? ob_snapshots.find(entry->entity_id())
                                                : ob_snapshots.end();
            if (found != ob_snapshots.end() &&
                static_cast<int>(found->second->level_index) != index)
                moves.emplace_back(entry.get(), found->second);
        }
    }
    for (const auto& [entity, record] : moves)
    {
        (void)og::mission::move_exactly(*entity,
                                        *og::mission::level_at(world, record->level_index),
                                        record->xpos, record->ypos);
    }
}

std::uint8_t capture_bool_byte(const bool& value)
{
    return value ? 1U : 0U;
}

template <typename GridSnapshot>
void capture_world_grid(const GameWorld& world,
                        GridSnapshot& snapshot,
                        std::vector<std::pair<short, short>> dirty_tiles,
                        bool keyframe)
{
    snapshot.grid_width = world.grid.w;
    snapshot.grid_height = world.grid.h;

    if (!world.grid.valid())
        return;

    const bool overflowed = dirty_tiles.size() > og::sim::MAX_GRID_DIRTY_TILES;
    snapshot.grid_dirty = keyframe || !dirty_tiles.empty();
    snapshot.grid_full_resend = keyframe || overflowed;

    if (snapshot.grid_full_resend)
    {
        const std::size_t grid_size =
            static_cast<std::size_t>(world.grid.w) * world.grid.h;
        snapshot.full_grid_data.assign(world.grid.data.get(),
                                       world.grid.data.get() + grid_size);
    }

    if (overflowed)
        dirty_tiles.clear();

    snapshot.grid_dirty_tiles.reserve(dirty_tiles.size());
    for (const auto& [x, y] : dirty_tiles)
    {
        if (x < 0 || y < 0 || x >= world.grid.w || y >= world.grid.h)
            continue;

        const std::size_t grid_index =
            static_cast<std::size_t>(y) * world.grid.w + static_cast<std::size_t>(x);
        snapshot.grid_dirty_tiles.push_back(
            {x, y, world.grid.data[grid_index]});
    }
}

void capture_entity_stats(const statistics& entity_stats,
                          og::sim::EntitySnapshot& snapshot)
{
    snapshot.hitpoints = entity_stats.hitpoints();
    snapshot.max_hitpoints = entity_stats.max_hitpoints();
    snapshot.magicpoints = entity_stats.magicpoints();
    snapshot.max_magicpoints = entity_stats.max_magicpoints();
    snapshot.max_heal_delay = entity_stats.max_heal_delay();
    snapshot.current_heal_delay = entity_stats.current_heal_delay();
    snapshot.max_magic_delay = entity_stats.max_magic_delay();
    snapshot.current_magic_delay = entity_stats.current_magic_delay();
    snapshot.magic_per_round = entity_stats.magic_per_round();
    snapshot.heal_per_round = entity_stats.heal_per_round();
    snapshot.armor = entity_stats.armor();
    snapshot.level = entity_stats.level();
    snapshot.bit_flags = entity_stats.bit_flags();
    snapshot.delete_me = entity_stats.delete_me();
    snapshot.frozen_delay = entity_stats.frozen_delay();
    snapshot.weapon_cost = entity_stats.weapon_cost();
    for (int i = 0; i < NUM_SPECIALS; ++i)
        snapshot.special_cost[i] = entity_stats.special_cost(i);
    snapshot.old_order = entity_stats.old_order();
    snapshot.old_family = entity_stats.old_family();
    snapshot.last_distance = entity_stats.last_distance();
    snapshot.current_distance = entity_stats.current_distance();
    snapshot.controller_id = entity_stats.controller_id();
}

og::sim::EntitySnapshot capture_entity_snapshot(walker& entity,
                                                bool keyframe,
                                                bool consume_dirty_state)
{
    entity.sync_ids_from_pointers();

    og::sim::EntitySnapshot snapshot;
    if (keyframe)
    {
        std::fill(std::begin(snapshot.dirty_mask),
                  std::end(snapshot.dirty_mask),
                  ~0ULL);
    }
    else
    {
        for (std::size_t i = 0; i < og::sim::kEntitySnapshotDirtyMaskWords; ++i)
            snapshot.dirty_mask[i] = entity.dirty_mask_word(i);
    }

    snapshot.guy_id = (entity.myguy != nullptr) ? entity.myguy->id
                                                : og::sim::kNoGuyId;
    snapshot.entity_id = entity.entity_id();
    snapshot.xpos = entity.xpos();
    snapshot.ypos = entity.ypos();
    snapshot.sizex = entity.sizex();
    snapshot.sizey = entity.sizey();
    snapshot.spawn_x = entity.spawn_x();
    snapshot.spawn_y = entity.spawn_y();
    snapshot.spawn_level = entity.spawn_level();
    snapshot.possess_link = entity.possess_link();
    snapshot.kit_state = entity.kit_state();
    snapshot.possess_ticks = entity.possess_ticks();
    snapshot.special_rest_left = entity.special_rest_left();
    snapshot.special_rest_slot = entity.special_rest_slot();
    snapshot.team_num = entity.team_num();
    snapshot.real_team_num = entity.real_team_num();
    snapshot.user = entity.user();
    snapshot.dead = entity.dead();
    snapshot.death_called = entity.death_called();
    snapshot.invulnerable_left = entity.invulnerable_left();
    snapshot.invisibility_left = entity.invisibility_left();
    snapshot.flight_left = entity.flight_left();
    snapshot.bonus_rounds = entity.bonus_rounds();
    snapshot.order = entity.order();
    snapshot.family = entity.family();
    snapshot.frame = entity.frame();
    snapshot.worldx = entity.worldx();
    snapshot.worldy = entity.worldy();
    snapshot.worldz = entity.worldz();

    snapshot.lastx = entity.lastx();
    snapshot.lasty = entity.lasty();
    snapshot.vz = entity.vz();
    snapshot.stepsize = entity.stepsize();
    snapshot.normal_stepsize = entity.normal_stepsize();
    snapshot.curdir = entity.curdir();
    snapshot.enddir = entity.enddir();
    snapshot.damage = entity.damage();
    snapshot.fire_frequency = entity.fire_frequency();
    snapshot.busy = entity.busy();
    snapshot.current_weapon = entity.current_weapon();
    snapshot.default_weapon = entity.default_weapon();
    snapshot.attack_lunge = entity.attack_lunge();
    snapshot.attack_lunge_angle = entity.attack_lunge_angle();
    snapshot.hit_recoil = entity.hit_recoil();
    snapshot.hit_recoil_angle = entity.hit_recoil_angle();
    snapshot.last_hitpoints = entity.last_hitpoints();
    snapshot.action = entity.action();
    snapshot.act_type = entity.act_type();
    snapshot.old_act_type = entity.old_act_type();
    snapshot.ani_type = entity.ani_type();
    snapshot.cycle = entity.cycle();
    snapshot.drawcycle = entity.drawcycle();
    snapshot.current_special = entity.current_special();
    snapshot.ignore = entity.ignore();
    snapshot.in_act = capture_bool_byte(entity.in_act());
    snapshot.shifter_down = entity.shifter_down();
    snapshot.yo_delay = entity.yo_delay();
    snapshot.skip_exit = entity.skip_exit();
    snapshot.outline = entity.outline();
    snapshot.hurt_flash = capture_bool_byte(entity.hurt_flash());
    snapshot.lifetime = entity.lifetime();
    snapshot.speed_bonus = entity.speed_bonus();
    snapshot.speed_bonus_left = entity.speed_bonus_left();
    snapshot.charm_left = entity.charm_left();
    snapshot.weapons_left = entity.weapons_left();
    snapshot.keys = entity.keys();
    snapshot.view_all = entity.view_all();
    snapshot.lineofsight = entity.lineofsight();
    snapshot.path_check_counter = entity.path_check_counter();
    snapshot.regen_delay = entity.regen_delay();
    snapshot.foe_id = entity.foe_id();
    snapshot.leader_id = entity.leader_id();
    snapshot.owner_id = entity.owner_id();
    snapshot.collide_ob_id = entity.collide_ob_id();

    capture_entity_stats(*entity.stats(), snapshot);

    if (const auto* weapon = dynamic_cast<const weap*>(&entity);
        weapon != nullptr)
    {
        snapshot.do_bounce = weapon->do_bounce();
    }
    else
    {
        snapshot.do_bounce = 0;
    }

    if (consume_dirty_state)
        entity.clear_dirty();
    return snapshot;
}

template <typename EntityList>
void capture_entity_list(EntityList& entities,
                         std::vector<og::sim::EntitySnapshot>& entity_snapshots,
                         std::vector<og::sim::GuySnapshot>& guy_snapshots,
                         std::unordered_set<int>& seen_guy_ids,
                         bool keyframe,
                         bool consume_dirty_state,
                         std::uint8_t level_index)
{
    entity_snapshots.reserve(entity_snapshots.size() + entities.size());
    for (const auto& entry : entities)
    {
        walker* const entity = entry.get();
        if (entity == nullptr)
            continue;

        // Delayed spawns: a dormant walker has not entered the world yet, so
        // it is invisible to snapshots (mirrors, replays and the wire format
        // first see it when it activates). Its dirty state is left alone; the
        // activation capture carries the full entity.
        if (entity->dormant())
            continue;

        if (entity->myguy != nullptr &&
            seen_guy_ids.insert(entity->myguy->id).second)
        {
            guy_snapshots.push_back(capture_guy_snapshot(*entity->myguy));
        }

        entity_snapshots.push_back(
            capture_entity_snapshot(*entity, keyframe, consume_dirty_state));
        entity_snapshots.back().level_index = level_index;
    }
}

std::vector<std::pair<short, short>> copy_grid_dirty_tiles(const GameWorld& world)
{
    return std::vector<std::pair<short, short>>(world.grid_dirty_tiles().begin(),
                                                world.grid_dirty_tiles().end());
}

// Copies the live respawn-engine + scripted-mode state into the snapshot,
// normalized: only the counted anchors and queue entries are carried (a
// world holding stale data past a count still compares equal to its wire
// round trip), and mode text keeps its NUL terminators by construction.
void capture_mode_state(const GameWorld& world, og::sim::WorldSnapshot& snapshot)
{
    const og::sim::RespawnState& respawn = world.respawn;
    snapshot.respawn.respawn_ticks = respawn.respawn_ticks;
    snapshot.respawn.respawn_serial = respawn.respawn_serial;
    for (int team = 0; team < 4; ++team)
    {
        snapshot.respawn.anchor_count[team] = std::min<std::uint8_t>(
            respawn.anchor_count[team], og::sim::kRespawnMaxAnchorsPerTeam);
        for (int i = 0; i < snapshot.respawn.anchor_count[team]; ++i)
        {
            snapshot.respawn.anchor_x[team][i] = respawn.anchor_x[team][i];
            snapshot.respawn.anchor_y[team][i] = respawn.anchor_y[team][i];
            snapshot.respawn.anchor_level[team][i] = respawn.anchor_level[team][i];
        }
    }
    snapshot.respawn.respawn_queue.assign(
        respawn.respawn_queue.begin(),
        respawn.respawn_queue.begin() +
            static_cast<std::ptrdiff_t>(std::min<std::size_t>(
                respawn.respawn_queue.size(),
                og::sim::kRespawnMaxQueueEntries)));

    snapshot.mode = world.mode;

    snapshot.ctf_requested_team_count = world.ctf_requested_team_count;
    snapshot.ctf_requested_capture_limit = world.ctf_requested_capture_limit;
    snapshot.ctf_requested_respawn_ticks = world.ctf_requested_respawn_ticks;
    snapshot.ctf_requested_strip_scenario_troops =
        world.ctf_requested_strip_scenario_troops;
    snapshot.ctf_requested_time_limit = world.ctf_requested_time_limit;
    for (std::size_t team = 0; team < snapshot.ctf_requested_fill.size();
         ++team)
    {
        snapshot.ctf_requested_fill[team] =
            static_cast<std::int16_t>(world.ctf_requested_fill[team]);
        snapshot.ctf_requested_map_units[team] =
            static_cast<std::int16_t>(world.ctf_requested_map_units[team]);
    }
}

// Rebuilds the world's RespawnState + ModeState from the snapshot.
// Constructing a fresh respawn state zeroes everything past the carried
// counts, mirroring capture normalization; counts are clamped and mode text
// NUL-terminated so a hand-crafted snapshot cannot overflow or smuggle
// unterminated text into the HUD renderers. An anchor whose level index
// names no level of the world's mission is dropped, as a record of such a
// level is: the anchors after it close up, so every anchor the world keeps
// stands in one of its levels.
void apply_mode_state(GameWorld& world, const og::sim::WorldSnapshot& snapshot)
{
    og::sim::RespawnState respawn;
    respawn.respawn_ticks = snapshot.respawn.respawn_ticks;
    respawn.respawn_serial = snapshot.respawn.respawn_serial;
    const int levels = og::mission::level_count(world);
    for (int team = 0; team < 4; ++team)
    {
        const int carried = std::min<int>(snapshot.respawn.anchor_count[team],
                                          og::sim::kRespawnMaxAnchorsPerTeam);
        for (int i = 0; i < carried; ++i)
        {
            if (snapshot.respawn.anchor_level[team][i] >= levels)
                continue;
            const int kept = respawn.anchor_count[team]++;
            respawn.anchor_x[team][kept] = snapshot.respawn.anchor_x[team][i];
            respawn.anchor_y[team][kept] = snapshot.respawn.anchor_y[team][i];
            respawn.anchor_level[team][kept] = snapshot.respawn.anchor_level[team][i];
        }
    }
    respawn.respawn_queue.assign(
        snapshot.respawn.respawn_queue.begin(),
        snapshot.respawn.respawn_queue.begin() +
            static_cast<std::ptrdiff_t>(std::min<std::size_t>(
                snapshot.respawn.respawn_queue.size(),
                og::sim::kRespawnMaxQueueEntries)));
    world.respawn = std::move(respawn);

    world.mode = snapshot.mode;
    world.mode.name.back() = '\0';
    for (og::sim::ModeHudLine& line : world.mode.hud)
        line.text.back() = '\0';

    // The retired TEAMS knob (A3): a crafted snapshot reaches this field
    // unchecked, and the host's own world holds 0, so the mirror snaps it
    // too — a mirror that kept 3 here would hash-mismatch every keyframe.
    world.ctf_requested_team_count = 0;
    world.ctf_requested_capture_limit = snapshot.ctf_requested_capture_limit;
    world.ctf_requested_respawn_ticks = snapshot.ctf_requested_respawn_ticks;
    // The retired TROOPS knob (B5): a crafted snapshot reaches this field
    // unchecked, and the host's own world holds 0, so the mirror snaps it
    // too — a mirror that kept 3 here would strip a cast the host fielded.
    world.ctf_requested_strip_scenario_troops = 0;
    // Sim-side twin of the lobby sanitizer / provider clamp (#241): a
    // crafted snapshot reaches this field unchecked, and a wild tick count
    // would let a mode's deadline underflow or outrun the 36000-tick loss
    // net of a level nobody plays. 0 stays 0 (the map's own value).
    world.ctf_requested_time_limit =
        snapshot.ctf_requested_time_limit != 0
            ? std::clamp<std::int16_t>(snapshot.ctf_requested_time_limit,
                                       720, 21600)
            : static_cast<std::int16_t>(0);
    // Same crafted-snapshot rule for the band knobs: a wild FILL code would
    // index past the mode's multiplier table, and a wild MAP UNITS value is
    // neither on nor off. The bound is the shared og::sim clamp, so the
    // mirror lands on exactly the value the lobby authority holds.
    for (std::size_t team = 0; team < world.ctf_requested_fill.size();
         ++team)
    {
        world.ctf_requested_fill[team] = static_cast<short>(
            og::sim::clamp_fill(snapshot.ctf_requested_fill[team]));
        world.ctf_requested_map_units[team] = static_cast<short>(
            og::sim::clamp_map_units(snapshot.ctf_requested_map_units[team]));
    }
}

// The ids every level of `world`'s mission holds in its object, effect and
// weapon lists: the ids its lookups know (the dead list is not indexed).
std::unordered_set<std::uint32_t> ids_held_by_levels(GameWorld& world)
{
    std::unordered_set<std::uint32_t> held;
    const auto gather = [&held](const GameWorld::EntityList& entities) {
        for (const auto& entry : entities)
        {
            if (entry != nullptr)
                held.insert(entry->entity_id());
        }
    };
    for (int index = 0; index < og::mission::level_count(world); ++index)
    {
        const GameWorld& level = *og::mission::level_at(world, index);
        gather(level.oblist);
        gather(level.fxlist);
        gather(level.weaplist);
    }
    return held;
}

og::sim::WorldSnapshot capture_snapshot_impl(GameWorld& world,
                                             bool keyframe,
                                             bool consume_transients,
                                             std::size_t* hash_payload_bytes = nullptr)
{
    og::sim::WorldSnapshot snapshot;
    snapshot.tick_count = world.tick_count_;
    snapshot.rng_state = world.rng_.state_;
    snapshot.level_tick_count = world.level_tick_count();

    snapshot.level_done = world.level_done;
    snapshot.game_ended = world.game_ended;
    snapshot.end = world.end;
    snapshot.retry = world.retry;
    snapshot.next_level = world.next_level;
    snapshot.ending = world.ending;

    snapshot.enemy_freeze = world.enemy_freeze;
    snapshot.timer_wait = world.timer_wait;
    snapshot.living_count = world.living_count;
    snapshot.control_hp = world.control_hp;
    snapshot.my_team = world.my_team;
    snapshot.allied_mode = world.allied_mode;
    snapshot.difficulty = world.difficulty;
    snapshot.withdraw_requested = world.withdraw_requested;
    snapshot.withdraw_level = world.withdraw_level;
    snapshot.guy_id_counter = world.guy_id_counter;
    std::copy(std::begin(world.m_score), std::end(world.m_score),
              std::begin(snapshot.m_score));

    snapshot.current_palette_id = world.current_palette_id;
    snapshot.pending_exit_prompt = world.pending_exit_prompt;
    snapshot.paused = world.paused;
    snapshot.pause_player_index = world.pause_player_index;
    snapshot.weather = static_cast<std::uint8_t>(world.weather());
    capture_mode_state(world, snapshot);
    snapshot.respawn_mode = world.respawn_mode;
    snapshot.generator_rate = world.generator_rate;
    snapshot.control_policy = world.control_policy;
    snapshot.player_machine = world.player_machine;
    snapshot.new_specials = world.new_specials != 0 ? 1 : 0;
    snapshot.gameplay_fixes = world.gameplay_fixes != 0 ? 1 : 0;

    // Every level of the mission (the world alone when it is none), in
    // index order: its entities join the one flat list of their kind, each
    // record stamped with the level's index, its removed ids join the one
    // list, and every level but the entry level adds its member to the tail.
    // A consuming capture takes each level's removed ids, dirty tiles and
    // entity dirty masks; a peek leaves them.
    std::unordered_set<int> seen_guy_ids;
    for (int index = 0; index < og::mission::level_count(world); ++index)
    {
        GameWorld& level = *og::mission::level_at(world, index);
        const auto level_index = static_cast<std::uint8_t>(index);
        capture_entity_list(level.oblist, snapshot.oblist, snapshot.guy_snapshots,
                            seen_guy_ids, keyframe, consume_transients, level_index);
        capture_entity_list(level.fxlist, snapshot.fxlist, snapshot.guy_snapshots,
                            seen_guy_ids, keyframe, consume_transients, level_index);
        capture_entity_list(level.weaplist, snapshot.weaplist, snapshot.guy_snapshots,
                            seen_guy_ids, keyframe, consume_transients, level_index);

        const std::vector<std::uint32_t> removed = consume_transients
            ? level.take_removed_entity_ids()
            : std::vector<std::uint32_t>(
                  level.removed_entity_ids().begin(), level.removed_entity_ids().end());
        snapshot.removed_entity_ids.insert(
            snapshot.removed_entity_ids.end(), removed.begin(), removed.end());

        std::vector<std::pair<short, short>> dirty_tiles =
            consume_transients ? level.take_grid_dirty_tiles() : copy_grid_dirty_tiles(level);
        if (index == 0)
        {
            capture_world_grid(level, snapshot, std::move(dirty_tiles), keyframe);
            continue;
        }
        og::sim::MemberSnapshot& member = snapshot.members.emplace_back();
        member.level_id = static_cast<std::int16_t>(level.id);
        member.awake = og::mission::is_awake(level);
        member.rng_state = level.rng_.state_;
        member.level_tick_count = level.level_tick_count();
        member.living_count = level.living_count;
        capture_world_grid(level, member, std::move(dirty_tiles), keyframe);
    }
    // An id present in any level at capture time is never a removed id (a
    // walker that changed level logs no removal, and none may be sent). The
    // ids the levels' object, effect and weapon lists hold (a dormant walker's
    // too, though it has no record) are gathered once: a lookup per removed id
    // would find it in no index and rebuild every level's for each.
    if (!snapshot.removed_entity_ids.empty())
    {
        const std::unordered_set<std::uint32_t> held = ids_held_by_levels(world);
        std::erase_if(snapshot.removed_entity_ids, [&held](std::uint32_t entity_id) {
            return held.contains(entity_id);
        });
    }
    snapshot.snapshot_hash =
        compute_snapshot_hash_impl(snapshot, &world, hash_payload_bytes);

    return snapshot;
}

og::sim::MeasuredKeyframe measured_keyframe_impl(GameWorld& world,
                                                 bool consume_transients)
{
    std::size_t hash_payload_bytes = 0;
    og::sim::MeasuredKeyframe measured;
    measured.snapshot =
        capture_snapshot_impl(world, true, consume_transients, &hash_payload_bytes);
    // The hash's payload is the keyframe's with its removed ids written as an
    // empty list and every grid's dirty tiles left out (a keyframe carries
    // every grid whole): add them back.
    std::size_t dirty_tiles = measured.snapshot.grid_dirty_tiles.size();
    for (const og::sim::MemberSnapshot& member : measured.snapshot.members)
        dirty_tiles += member.grid_dirty_tiles.size();
    measured.payload_bytes =
        hash_payload_bytes +
        measured.snapshot.removed_entity_ids.size() * sizeof(std::uint32_t) +
        dirty_tiles * kGridDirtyTileWireBytes;
    return measured;
}

} // namespace

namespace og::sim {

WorldSnapshot capture_snapshot(GameWorld& world)
{
    return capture_snapshot_impl(world, false, true);
}

WorldSnapshot capture_keyframe_snapshot(GameWorld& world)
{
    return capture_snapshot_impl(world, true, true);
}

WorldSnapshot peek_snapshot(GameWorld& world)
{
    return capture_snapshot_impl(world, false, false);
}

WorldSnapshot peek_keyframe_snapshot(GameWorld& world)
{
    return capture_snapshot_impl(world, true, false);
}

MeasuredKeyframe capture_measured_keyframe(GameWorld& world)
{
    return measured_keyframe_impl(world, true);
}

MeasuredKeyframe peek_measured_keyframe(GameWorld& world)
{
    return measured_keyframe_impl(world, false);
}

namespace {

void serialize_event_payload(std::vector<std::uint8_t>& buffer,
                             const og::sim::Event& event)
{
    append_u32(buffer, event.tick);
    append_u32(buffer, static_cast<std::uint32_t>(event.kind));
    append_u32(buffer, event.a);
    append_u32(buffer, event.b);
    append_u32(buffer, static_cast<std::uint32_t>(event.target_player));
    append_string(buffer, event.text);
    // The third scalar rides AFTER the string so every field that predates it
    // (including the #230 target_player position) keeps its byte offset.
    append_u32(buffer, event.c);
    // Protocol v24: the index of the mission level the event happened in,
    // last, for the same reason.
    append_u8(buffer, event.level);
}

og::sim::Event deserialize_event_payload(ByteReader& reader,
                                         std::size_t index,
                                         const char* batch_name)
{
    const std::string prefix =
        std::string(batch_name) + ".events[" + std::to_string(index) + "]";

    og::sim::Event event;
    event.tick = reader.read_u32((prefix + ".tick").c_str());
    event.kind = static_cast<og::sim::EventKind>(
        reader.read_u32((prefix + ".kind").c_str()));
    event.a = reader.read_u32((prefix + ".a").c_str());
    event.b = reader.read_u32((prefix + ".b").c_str());
    event.target_player = static_cast<std::int32_t>(
        reader.read_u32((prefix + ".target_player").c_str()));
    event.text = reader.read_string((prefix + ".text").c_str());
    event.c = reader.read_u32((prefix + ".c").c_str());
    event.level = reader.read_u8((prefix + ".level").c_str());
    return event;
}

std::vector<std::uint8_t> serialize_event_batch_payload(
    const og::sim::SimEventBatch& batch,
    const char* batch_name)
{
    std::vector<std::uint8_t> payload;
    payload.reserve(16 + (batch.events.size() * 28));
    append_u32(payload, batch.sequence);
    if (batch.events.size() > std::numeric_limits<std::uint32_t>::max())
    {
        throw std::runtime_error(std::string(batch_name) +
                                 ": event count exceeds 32-bit wire length");
    }
    append_u32(payload, static_cast<std::uint32_t>(batch.events.size()));
    for (const auto& event : batch.events)
        serialize_event_payload(payload, event);
    return payload;
}

og::sim::SimEventBatch deserialize_event_batch_payload(
    std::span<const std::uint8_t> payload,
    const char* batch_name)
{
    ByteReader reader(payload.data(), payload.size(), batch_name);
    og::sim::SimEventBatch batch;
    batch.sequence = reader.read_u32("event_batch.sequence");
    const std::uint32_t event_count = read_bounded_count(
        reader, "event_batch.count",
        static_cast<std::uint32_t>(og::sim::kMaxEventBatchEvents), batch_name);
    batch.events.reserve(event_count);
    for (std::uint32_t i = 0; i < event_count; ++i)
        batch.events.push_back(
            deserialize_event_payload(reader, i, "event_batch"));
    reader.finish(batch_name);
    return batch;
}

// The payload of one classic message of `message_type`: the bytes after a
// header that names that type and states exactly their length.
std::span<const std::uint8_t> classic_message_payload(
    std::span<const std::uint8_t> data,
    std::uint8_t message_type,
    const std::string& name)
{
    if (data.data() == nullptr || data.size() < kMessageHeaderSize)
        throw std::runtime_error(name + ": truncated header");

    og::sim::TransportEnvelope envelope;
    if (!decode_transport_envelope(data, envelope))
    {
        throw std::runtime_error(name + ": unsupported protocol version " +
                                 std::to_string(data[0]));
    }
    if (envelope.message_type != message_type)
    {
        throw std::runtime_error(name + ": unexpected message type " +
                                 std::to_string(envelope.message_type));
    }
    if (data.size() != kMessageHeaderSize + envelope.payload_length)
        throw std::runtime_error(name + ": payload length mismatch");
    return data.subspan(kMessageHeaderSize, envelope.payload_length);
}

// The one classic message of `frames`, which a single-message form returns:
// a payload that needs parts (or cannot be sent at all) throws.
std::vector<std::uint8_t> one_message(og::sim::MessageFrames frames,
                                      const std::string& name)
{
    if (frames.size() != 1)
        throw std::runtime_error(name + ": payload exceeds 16-bit wire length");
    return std::move(frames.front());
}

// A batch above kMaxEventBatchEvents is sent as nothing: every reader would
// refuse it.
og::sim::MessageFrames event_batch_frames(std::uint8_t message_type,
                                          const og::sim::SimEventBatch& batch,
                                          const char* batch_name)
{
    if (batch.events.size() > og::sim::kMaxEventBatchEvents)
        return {};
    return og::sim::frame_message(message_type,
                                  serialize_event_batch_payload(batch, batch_name));
}

} // namespace

std::size_t snapshot_payload_size(const WorldSnapshot& snapshot)
{
    return serialize_snapshot_payload(snapshot).size();
}

MessageFrames snapshot_message_frames(const WorldSnapshot& snapshot)
{
    const std::vector<std::uint8_t> payload = serialize_snapshot_payload(snapshot);
    if (payload.size() > kMaxMessagePayloadBytes)
        return {};
    return frame_message(kSnapshotMessageType, compress_zlib_payload(payload));
}

std::vector<std::uint8_t> serialize_snapshot(const WorldSnapshot& snapshot)
{
    return one_message(snapshot_message_frames(snapshot), "snapshot message");
}

WorldSnapshot deserialize_snapshot_message_payload(std::span<const std::uint8_t> payload)
{
    return deserialize_snapshot_payload(
        decompress_zlib_payload(payload.data(), payload.size()));
}

WorldSnapshot deserialize_snapshot(std::span<const std::uint8_t> data)
{
    return deserialize_snapshot_message_payload(
        classic_message_payload(data, kSnapshotMessageType, "snapshot message"));
}

WorldSnapshot deserialize_snapshot_frames(std::span<const std::uint8_t> frames)
{
    const std::optional<WholeMessage> whole = read_one_message(frames);
    if (!whole.has_value() || whole->type != kSnapshotMessageType)
        throw std::runtime_error("snapshot frames: not one whole keyframe");
    return deserialize_snapshot_message_payload(whole->payload);
}

MessageFrames delta_message_frames(const WorldSnapshot& delta)
{
    const std::vector<std::uint8_t> payload = serialize_delta_payload(delta);
    if (payload.size() > kMaxMessagePayloadBytes)
        return {};
    const std::vector<std::uint8_t> compressed = compress_zlib_payload(payload);
    const bool use_uncompressed = compressed.size() >= payload.size();
    const std::vector<std::uint8_t>& wire_payload =
        use_uncompressed ? payload : compressed;

    std::vector<std::uint8_t> carried;
    carried.reserve(kDeltaWirePayloadHeaderSize + wire_payload.size());
    carried.push_back(use_uncompressed ? kDeltaPayloadUncompressedFlag : 0U);
    append_bytes(carried, wire_payload.data(), wire_payload.size());
    return frame_message(kDeltaSnapshotMessageType, carried);
}

std::vector<std::uint8_t> serialize_delta(const WorldSnapshot& delta)
{
    return one_message(delta_message_frames(delta), "delta message");
}

WorldSnapshot deserialize_delta_message_payload(std::span<const std::uint8_t> payload)
{
    if (payload.size() < kDeltaWirePayloadHeaderSize)
        throw std::runtime_error("delta message: truncated payload flags");

    const std::uint8_t payload_flags = payload[0];
    if ((payload_flags & ~kDeltaPayloadSupportedFlags) != 0)
    {
        throw std::runtime_error(
            "delta message: unsupported payload flags " +
            std::to_string(payload_flags));
    }
    const bool payload_is_uncompressed =
        (payload_flags & kDeltaPayloadUncompressedFlag) != 0;
    const std::span<const std::uint8_t> wire_payload =
        payload.subspan(kDeltaWirePayloadHeaderSize);

    std::vector<std::uint8_t> raw;
    if (payload_is_uncompressed)
    {
        raw.assign(wire_payload.begin(), wire_payload.end());
    }
    else
    {
        raw = decompress_zlib_payload(wire_payload.data(), wire_payload.size());
    }

    return deserialize_delta_payload(raw);
}

WorldSnapshot deserialize_delta(std::span<const std::uint8_t> data)
{
    return deserialize_delta_message_payload(
        classic_message_payload(data, kDeltaSnapshotMessageType, "delta message"));
}

MessageFrames sim_event_batch_message_frames(const SimEventBatch& batch)
{
    return event_batch_frames(kSimEventBatchMessageType, batch, "sim event batch");
}

std::vector<std::uint8_t> serialize_sim_event_batch(const SimEventBatch& batch)
{
    return one_message(sim_event_batch_message_frames(batch), "sim event batch");
}

SimEventBatch deserialize_sim_event_batch_message_payload(
    std::span<const std::uint8_t> payload)
{
    return deserialize_event_batch_payload(payload, "sim event batch");
}

SimEventBatch deserialize_sim_event_batch(std::span<const std::uint8_t> data)
{
    return deserialize_sim_event_batch_message_payload(classic_message_payload(
        data, kSimEventBatchMessageType, "sim event batch"));
}

MessageFrames game_flow_event_batch_message_frames(const SimEventBatch& batch)
{
    return event_batch_frames(kGameFlowEventBatchMessageType, batch,
                              "game flow event batch");
}

std::vector<std::uint8_t> serialize_game_flow_event_batch(
    const SimEventBatch& batch)
{
    return one_message(game_flow_event_batch_message_frames(batch),
                       "game flow event batch");
}

SimEventBatch deserialize_game_flow_event_batch_message_payload(
    std::span<const std::uint8_t> payload)
{
    return deserialize_event_batch_payload(payload, "game flow event batch");
}

SimEventBatch deserialize_game_flow_event_batch(std::span<const std::uint8_t> data)
{
    return deserialize_game_flow_event_batch_message_payload(classic_message_payload(
        data, kGameFlowEventBatchMessageType, "game flow event batch"));
}

bool is_game_flow_event(EventKind kind) noexcept
{
    switch (kind)
    {
    case EventKind::EndGame:
    case EventKind::SetEnd:
    case EventKind::RequestExitConfirmation:
    case EventKind::WithdrawToLevel:
    case EventKind::ScoreChange:
    case EventKind::DamageTile:
        return true;

    case EventKind::None:
    case EventKind::PlaySound:
    case EventKind::Notification:
    case EventKind::SetPalette:
    case EventKind::RequestRedraw:
    case EventKind::DamageNumber:
    // A move between levels only tells the display how to show it.
    case EventKind::LevelMove:
        return false;
    }

    return false;
}

void normalize_endgame_event_order(GameFlowEventBatch& batch)
{
    std::stable_sort(
        batch.events.begin(), batch.events.end(),
        [](const Event& lhs, const Event& rhs) {
            return lhs.kind != EventKind::EndGame &&
                   rhs.kind == EventKind::EndGame;
        });
}

void split_event_batches(const SimEventBatch& source,
                         SimEventBatch& sim_batch,
                         GameFlowEventBatch& game_flow_batch)
{
    sim_batch.sequence = source.sequence;
    sim_batch.events.clear();
    sim_batch.events.reserve(source.events.size());

    game_flow_batch.sequence = source.sequence;
    game_flow_batch.events.clear();
    game_flow_batch.events.reserve(source.events.size());

    for (const auto& event : source.events)
    {
        if (is_game_flow_event(event.kind))
            game_flow_batch.events.push_back(event);
        else
            sim_batch.events.push_back(event);
    }

    normalize_endgame_event_order(game_flow_batch);
}

bool apply_snapshot(GameWorld& world, const WorldSnapshot& snapshot)
{
    ApplyingSnapshotGuard applying_guard(world);

    GameplayContext gameplay_context;
    const bool has_context = world.populate_gameplay_context(gameplay_context);
    assert(has_context && gameplay_context.world == &world &&
           "apply_snapshot requires a bound gameplay context for the target world");
    if (!has_context || gameplay_context.world != &world)
    {
        LogError("apply_snapshot: missing gameplay context bindings for world {}\n",
                 world.id);
        return false;
    }

    GameplayContext* installed_context = &gameplay_context;
    if (current_game != nullptr &&
        current_game->world == &world &&
        current_game->save == gameplay_context.save &&
        current_game->sim_events == gameplay_context.sim_events &&
        current_game->config == gameplay_context.config)
    {
        installed_context = current_game;
    }

    // Snapshot application may target a world whose bound event sink differs
    // from the ambient session context (for example, benchmark/test harnesses
    // that swap in a dedicated SimEventLog). Install the world-bound context
    // temporarily instead of assuming the ambient pointer is already exact.
    struct ScopedSnapshotGameplayContext final
    {
        explicit ScopedSnapshotGameplayContext(GameplayContext* context)
            : previous_(current_game)
        {
            current_game = context;
        }

        ~ScopedSnapshotGameplayContext()
        {
            current_game = previous_;
        }

        ScopedSnapshotGameplayContext(const ScopedSnapshotGameplayContext&) = delete;
        ScopedSnapshotGameplayContext& operator=(const ScopedSnapshotGameplayContext&) = delete;

        GameplayContext* previous_ = nullptr;
    } gameplay_guard(installed_context);

    SimEventLogSuppressGuard event_guard(*gameplay_context.sim_events);

    // A snapshot of another mission is refused whole, before anything is
    // written: it fails the way a full grid of the wrong size does (the
    // client counts it as a strike).
    if (!snapshot_fits_mission(world, snapshot))
    {
        LogError("apply_snapshot: the snapshot's mission ({} other levels) is not "
                 "this world's ({} levels)\n",
                 snapshot.members.size(), og::mission::level_count(world));
        return false;
    }

    world.tick_count_ = snapshot.tick_count;
    apply_level_tick_count(world, snapshot.level_tick_count);

    world.level_done = snapshot.level_done;
    world.game_ended = snapshot.game_ended;
    world.end = snapshot.end;
    world.retry = snapshot.retry;
    world.next_level = snapshot.next_level;
    world.ending = snapshot.ending;
    world.enemy_freeze = snapshot.enemy_freeze;
    world.timer_wait = snapshot.timer_wait;
    world.control_hp = snapshot.control_hp;
    world.my_team = snapshot.my_team;
    world.allied_mode = snapshot.allied_mode;
    world.difficulty = snapshot.difficulty;
    world.withdraw_requested = snapshot.withdraw_requested;
    world.withdraw_level = snapshot.withdraw_level;
    world.guy_id_counter = snapshot.guy_id_counter;
    std::copy(std::begin(snapshot.m_score), std::end(snapshot.m_score),
              std::begin(world.m_score));
    world.current_palette_id = snapshot.current_palette_id;
    world.pending_exit_prompt = snapshot.pending_exit_prompt;
    world.paused = snapshot.paused;
    world.pause_player_index = snapshot.pause_player_index;
    // Weather is render-only world state; clamp unknown wire values to None
    // rather than trusting the peer byte.
    world.set_weather(
        snapshot.weather <= static_cast<std::uint8_t>(WeatherKind::Snow)
            ? static_cast<WeatherKind>(snapshot.weather)
            : WeatherKind::None);
    apply_mode_state(world, snapshot);
    world.respawn_mode = snapshot.respawn_mode;
    world.generator_rate = snapshot.generator_rate;
    world.control_policy = snapshot.control_policy;
    world.player_machine = snapshot.player_machine;
    // Sim-side clamp: a crafted snapshot reaches this unchecked.
    world.new_specials = snapshot.new_specials != 0 ? 1 : 0;
    world.gameplay_fixes = snapshot.gameplay_fixes != 0 ? 1 : 0;

    GuyStorage guy_storage;
    GuyLookup guy_lookup;
    guy_storage.reserve(snapshot.guy_snapshots.size());
    guy_lookup.reserve(snapshot.guy_snapshots.size());
    for (const auto& guy_snapshot : snapshot.guy_snapshots)
    {
        auto applied_guy = std::make_unique<guy>(guy_snapshot.family);
        apply_guy_snapshot(*applied_guy, guy_snapshot);
        guy_lookup[guy_snapshot.guy_id] = applied_guy.get();
        guy_storage[guy_snapshot.guy_id] = std::move(applied_guy);
    }
    world.guy_id_counter = snapshot.guy_id_counter;

    const int level_count = og::mission::level_count(world);
    std::vector<LevelRecords> records(static_cast<std::size_t>(level_count));
    EntitySnapshotLookup ob_snapshots;
    EntitySnapshotLookup fx_snapshots;
    EntitySnapshotLookup weap_snapshots;
    partition_entity_records(snapshot.oblist, &LevelRecords::ob, records, ob_snapshots);
    partition_entity_records(snapshot.fxlist, &LevelRecords::fx, records, fx_snapshots);
    partition_entity_records(snapshot.weaplist, &LevelRecords::weap, records, weap_snapshots);

    og::mission::for_each_level(world, [](GameWorld& level) {
        clear_entity_guy_links(level.oblist);
        clear_entity_guy_links(level.fxlist);
        clear_entity_guy_links(level.weaplist);
    });

    move_walkers_to_their_levels(world, ob_snapshots);

    // Each level under its scope: an entity created there draws from the
    // level's stream and is made by the level's factory.
    og::mission::for_each_level(world, [&](GameWorld& level) {
        const auto level_index = static_cast<std::uint8_t>(og::mission::index_of(level));
        const LevelRecords& own = records[level_index];
        remove_missing_entities(level, level.oblist, ob_snapshots, level_index);
        remove_missing_entities(level, level.fxlist, fx_snapshots, level_index);
        remove_missing_entities(level, level.weaplist, weap_snapshots, level_index);

        update_existing_entities(level, level.oblist, ob_snapshots);
        update_existing_entities(level, level.fxlist, fx_snapshots);
        update_existing_entities(level, level.weaplist, weap_snapshots);

        create_missing_entities(level, level.oblist, own.ob);
        create_missing_entities(level, level.fxlist, own.fx);
        create_missing_entities(level, level.weaplist, own.weap);
    });

    // Cross-references resolve inside each entity's own level.
    og::mission::for_each_level(world, [](GameWorld& level) {
        std::unordered_map<std::uint32_t, walker*> live_entities;
        live_entities.reserve(
            level.oblist.size() + level.fxlist.size() + level.weaplist.size());
        append_entities_to_index(level.oblist, live_entities);
        append_entities_to_index(level.fxlist, live_entities);
        append_entities_to_index(level.weaplist, live_entities);
        resolve_cross_references(level, live_entities);
    });
    rebind_guys(world, ob_snapshots, fx_snapshots, weap_snapshots,
                guy_storage, guy_lookup);
    bool grid_applied = apply_grid_snapshot(world, snapshot);
    for (std::size_t i = 0; i < snapshot.members.size(); ++i)
    {
        GameWorld& level = *og::mission::level_at(world, static_cast<int>(i + 1));
        grid_applied = apply_grid_snapshot(level, snapshot.members[i]) && grid_applied;
    }
    og::mission::for_each_level(world, [&records](GameWorld& level) {
        const LevelRecords& own =
            records[static_cast<std::size_t>(og::mission::index_of(level))];
        rebuild_obmap(level);
        reorder_entity_list(level.oblist, own.ob);
        reorder_entity_list(level.fxlist, own.fx);
        reorder_entity_list(level.weaplist, own.weap);
        level.dead_list.clear();
        level.clear_removed_entity_ids();
        level.clear_grid_dirty_tiles();
        clear_entity_dirty_masks(level);
    });

    // The levels' own scalars last: a move between levels changed the living
    // counts, and walker construction rolls path_check_counter from the
    // level's RNG, so each random state is restored after all apply-side
    // effects (the entry level's very last).
    for (std::size_t i = 0; i < snapshot.members.size(); ++i)
    {
        const MemberSnapshot& member = snapshot.members[i];
        const int index = static_cast<int>(i + 1);
        GameWorld& level = *og::mission::level_at(world, index);
        level.living_count = member.living_count;
        apply_level_tick_count(level, member.level_tick_count);
        world.mission()->set_awake(index, member.awake);
        level.rng_.state_ = member.rng_state;
    }
    // Every other level holds the settings the entry level was given at the
    // top: each level was entered under its scope (for_each_level) after
    // that, and a scope hands the settings over (hand_over), so the apply
    // makes no pass of its own.
    world.living_count = snapshot.living_count;
    world.rng_.state_ = snapshot.rng_state;
    return grid_applied;
}

void apply_delta(WorldSnapshot& baseline, const WorldSnapshot& delta)
{
    baseline.tick_count = delta.tick_count;
    baseline.rng_state = delta.rng_state;
    baseline.level_tick_count = delta.level_tick_count;
    baseline.level_done = delta.level_done;
    baseline.game_ended = delta.game_ended;
    baseline.end = delta.end;
    baseline.retry = delta.retry;
    baseline.next_level = delta.next_level;
    baseline.ending = delta.ending;
    baseline.enemy_freeze = delta.enemy_freeze;
    baseline.timer_wait = delta.timer_wait;
    baseline.living_count = delta.living_count;
    baseline.control_hp = delta.control_hp;
    baseline.my_team = delta.my_team;
    baseline.allied_mode = delta.allied_mode;
    baseline.difficulty = delta.difficulty;
    baseline.withdraw_requested = delta.withdraw_requested;
    baseline.withdraw_level = delta.withdraw_level;
    baseline.guy_id_counter = delta.guy_id_counter;
    std::copy(std::begin(delta.m_score), std::end(delta.m_score),
              std::begin(baseline.m_score));
    baseline.current_palette_id = delta.current_palette_id;
    baseline.pending_exit_prompt = delta.pending_exit_prompt;
    baseline.paused = delta.paused;
    baseline.pause_player_index = delta.pause_player_index;
    baseline.weather = delta.weather;
    baseline.snapshot_hash = delta.snapshot_hash;

    baseline.respawn = delta.respawn;
    baseline.mode = delta.mode;
    baseline.ctf_requested_team_count = delta.ctf_requested_team_count;
    baseline.ctf_requested_capture_limit = delta.ctf_requested_capture_limit;
    baseline.ctf_requested_respawn_ticks = delta.ctf_requested_respawn_ticks;
    baseline.ctf_requested_strip_scenario_troops =
        delta.ctf_requested_strip_scenario_troops;
    baseline.ctf_requested_time_limit = delta.ctf_requested_time_limit;
    baseline.ctf_requested_fill = delta.ctf_requested_fill;
    baseline.ctf_requested_map_units = delta.ctf_requested_map_units;
    baseline.respawn_mode = delta.respawn_mode;
    baseline.generator_rate = delta.generator_rate;
    baseline.control_policy = delta.control_policy;
    baseline.player_machine = delta.player_machine;
    baseline.new_specials = delta.new_specials;
    baseline.gameplay_fixes = delta.gameplay_fixes;

    apply_delta_grid(baseline, delta);
    baseline.guy_snapshots = delta.guy_snapshots;
    std::vector<std::uint32_t> removed_entity_ids;
    removed_entity_ids.reserve(delta.removed_entity_ids.size());

    apply_delta_entity_list(baseline.oblist, baseline.fxlist, baseline.weaplist,
                            delta.oblist, removed_entity_ids);
    apply_delta_entity_list(baseline.fxlist, baseline.oblist, baseline.weaplist,
                            delta.fxlist, removed_entity_ids);
    apply_delta_entity_list(baseline.weaplist, baseline.oblist, baseline.fxlist,
                            delta.weaplist, removed_entity_ids);
    reorder_entity_snapshots(baseline.oblist, delta.oblist);
    reorder_entity_snapshots(baseline.fxlist, delta.fxlist);
    reorder_entity_snapshots(baseline.weaplist, delta.weaplist);
    baseline.removed_entity_ids.clear();

    // The tail: each member's scalars are copied and its grid merged like
    // the entry level's. A delta of another member count (another mission)
    // starts the members it adds from nothing.
    baseline.members.resize(delta.members.size());
    for (std::size_t i = 0; i < delta.members.size(); ++i)
    {
        MemberSnapshot& member = baseline.members[i];
        const MemberSnapshot& update = delta.members[i];
        member.level_id = update.level_id;
        member.awake = update.awake;
        member.rng_state = update.rng_state;
        member.level_tick_count = update.level_tick_count;
        member.living_count = update.living_count;
        apply_delta_grid(member, update);
    }
}

SimEventBatch drain_sim_events(SimEventLog& log)
{
    SimEventBatch batch;
    batch.sequence = log.current_tick_;
    batch.events = log.drain();
    return batch;
}

std::uint32_t compute_snapshot_hash(const WorldSnapshot& snapshot)
{
    return compute_snapshot_hash_impl(snapshot);
}

} // namespace og::sim
