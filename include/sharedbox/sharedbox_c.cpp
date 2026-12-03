// sharedbox_c.cpp: the functions of sharedbox_c.h. Each converts its arguments and calls sharedbox.hpp.
#include <sharedbox/sharedbox.hpp>
#include <sharedbox/sharedbox_c.h>

#include <array>
#include <chrono>
#include <complex>
#include <cstring>
#include <memory>
#include <new>
#include <span>

namespace {

using bytes_in = std::span<const std::byte>;
using bytes_out = std::span<std::byte>;

// The sharedbox::handle behind a struct made by sbx_open or sbx_import, or nullptr for any other.
sharedbox::handle *owned(const sbx_handle *h) {
    if (h == nullptr || h->release != sharedbox::detail::release_owned)
        return nullptr;
    return static_cast<sharedbox::handle *>(h->private_data);
}

// Reads field, if its kind passes kind_ok, into a buffer of its size and hands the bytes to use.
template <class KindOk, class Use> int read_as(const sbx_handle *h, uint16_t field, KindOk kind_ok, Use use) {
    const sharedbox::handle *owner = owned(h);
    if (owner == nullptr || field >= owner->field_count() || !kind_ok(owner->field(field).kind))
        return SBX_E_RANGE;
    const std::size_t size = owner->field(field).capacity;
    std::byte small[16];
    std::unique_ptr<std::byte[]> large;
    std::byte *buf = small;
    if (size > sizeof small) {
        large.reset(new (std::nothrow) std::byte[size]);
        if (large == nullptr)
            return SBX_E_OS;
        buf = large.get();
    }
    const auto read = owner->read(field, {buf, size});
    if (!read)
        return static_cast<int>(read.error().code);
    return use(owner->field_type(field), bytes_in(buf, read->len));
}

// Encodes into a buffer of N bytes with encode, then writes it to field if its kind passes kind_ok.
template <std::size_t N, class KindOk, class Encode>
int write_as(sbx_handle *h, uint16_t field, KindOk kind_ok, double lock_timeout, Encode encode) {
    sharedbox::handle *owner = owned(h);
    if (owner == nullptr || field >= owner->field_count() || !kind_ok(owner->field(field).kind))
        return SBX_E_RANGE;
    std::array<std::byte, N> buf{};
    if (const sharedbox::status rc = encode(owner->field_type(field), bytes_out(buf)); rc != sharedbox::status::ok)
        return static_cast<int>(rc);
    const sharedbox::value v{field, buf};
    const auto written = owner->write({&v, 1}, sharedbox::seconds(lock_timeout));
    return written ? SBX_OK : static_cast<int>(written.error().code);
}

auto is(std::uint8_t kind) {
    return [kind](std::uint8_t k) { return k == kind; };
}

bool positioned(std::uint8_t k) { return k == sharedbox::kind_enum || k == sharedbox::kind_literal; }

// The code of a decode that failed, else SBX_OK after set took the value.
template <class T, class Set> int decoded(sharedbox::result<T> &&got, Set set) {
    if (!got)
        return static_cast<int>(got.error().code);
    set(*got);
    return SBX_OK;
}

// The type of the field and the bytes of the element or key at item, when the field is of the given kind of
// collection and the pointers are not null.
struct bounded_args {
    sharedbox::type_view type;
    bytes_in item;
};

std::optional<bounded_args> bounded_args_of(const sbx_handle *h, uint16_t field, std::uint8_t kind,
                                            const void *bytes, const void *item) {
    const sharedbox::handle *owner = owned(h);
    if (owner == nullptr || field >= owner->field_count() || bytes == nullptr || item == nullptr)
        return std::nullopt;
    const sharedbox::type_view type = owner->field_type(field);
    if (type.kind() != kind)
        return std::nullopt;
    return bounded_args{type, bytes_in(static_cast<const std::byte *>(item), type.member(0).size())};
}

int fill(sharedbox::result<sharedbox::handle> &&opened, sbx_handle *out) {
    if (!opened)
        return static_cast<int>(opened.error().code);
    return static_cast<int>(sharedbox::detail::export_into(std::move(*opened), *out));
}

} // namespace

extern "C" {

int sbx_open(const char *name, double timeout, sbx_handle *out) {
    if (name == nullptr || out == nullptr)
        return SBX_E_RANGE;
    *out = sbx_handle{};
    return fill(sharedbox::handle::open(name, sharedbox::seconds(timeout)), out);
}

int sbx_import(sbx_handle *capsule, sbx_handle *out) {
    if (out == nullptr)
        return SBX_E_RANGE;
    *out = sbx_handle{};
    return fill(sharedbox::handle::from_capsule(capsule), out);
}

int sbx_read(const sbx_handle *h, uint16_t field, void *buf, size_t cap, size_t *len, uint64_t *version) {
    const sharedbox::handle *owner = owned(h);
    if (owner == nullptr || (buf == nullptr && cap > 0))
        return SBX_E_RANGE;
    const auto read = owner->read(field, {static_cast<std::byte *>(buf), cap});
    if (!read)
        return static_cast<int>(read.error().code);
    if (len != nullptr)
        *len = read->len;
    if (version != nullptr)
        *version = read->version;
    return read->len > cap ? SBX_E_RANGE : SBX_OK;
}

int sbx_write(sbx_handle *h, const sbx_value *values, size_t n, double lock_timeout) {
    sharedbox::handle *owner = owned(h);
    if (owner == nullptr || (n > 0 && values == nullptr))
        return SBX_E_RANGE;
    sharedbox::value few[16];
    std::unique_ptr<sharedbox::value[]> many;
    sharedbox::value *converted = few;
    if (n > std::size(few)) {
        many.reset(new (std::nothrow) sharedbox::value[n]);
        if (many == nullptr)
            return SBX_E_OS;
        converted = many.get();
    }
    for (size_t i = 0; i < n; ++i) {
        if (values[i].len > 0 && values[i].data == nullptr)
            return SBX_E_RANGE;
        converted[i] = {values[i].field, {static_cast<const std::byte *>(values[i].data), values[i].len}};
    }
    const auto written = owner->write({converted, n}, sharedbox::seconds(lock_timeout));
    return written ? SBX_OK : static_cast<int>(written.error().code);
}

uint64_t sbx_schema_hash(const sbx_handle *h) {
    const sharedbox::handle *owner = owned(h);
    return owner == nullptr ? 0 : owner->schema_hash();
}

int sbx_field_desc(const sbx_handle *h, uint16_t field, uint8_t *kind, const void **desc, size_t *len) {
    const sharedbox::handle *owner = owned(h);
    if (owner == nullptr || kind == nullptr || desc == nullptr || len == nullptr || field >= owner->field_count())
        return SBX_E_RANGE;
    const auto bytes = owner->field_type(field).description();
    *kind = owner->field(field).kind;
    *desc = bytes.empty() ? nullptr : bytes.data();
    *len = bytes.size();
    return SBX_OK;
}

int sbx_read_complex(const sbx_handle *h, uint16_t field, double out[2]) {
    if (out == nullptr)
        return SBX_E_RANGE;
    return read_as(h, field, is(sharedbox::kind_complex), [&](sharedbox::type_view, bytes_in b) {
        return decoded(sharedbox::decode_complex(b), [&](const auto &got) {
            out[0] = got.real();
            out[1] = got.imag();
        });
    });
}

int sbx_write_complex(sbx_handle *h, uint16_t field, const double value[2], double lock_timeout) {
    if (value == nullptr)
        return SBX_E_RANGE;
    return write_as<16>(
        h, field, is(sharedbox::kind_complex), lock_timeout,
        [&](sharedbox::type_view, bytes_out b) { return sharedbox::encode_complex({value[0], value[1]}, b); });
}

int sbx_read_float16(const sbx_handle *h, uint16_t field, float *out) {
    if (out == nullptr)
        return SBX_E_RANGE;
    return read_as(h, field, is(sharedbox::kind_float16), [&](sharedbox::type_view, bytes_in b) {
        return decoded(sharedbox::decode_float16(b), [&](const auto &got) { *out = static_cast<float>(got); });
    });
}

int sbx_write_float16(sbx_handle *h, uint16_t field, double value, double lock_timeout) {
    return write_as<2>(h, field, is(sharedbox::kind_float16), lock_timeout,
                       [&](sharedbox::type_view, bytes_out b) { return sharedbox::encode_float16(value, b); });
}

int sbx_read_float32(const sbx_handle *h, uint16_t field, float *out) {
    if (out == nullptr)
        return SBX_E_RANGE;
    return read_as(h, field, is(sharedbox::kind_float32), [&](sharedbox::type_view, bytes_in b) {
        return decoded(sharedbox::decode_float32(b), [&](const auto &got) { *out = static_cast<float>(got); });
    });
}

int sbx_write_float32(sbx_handle *h, uint16_t field, double value, double lock_timeout) {
    return write_as<4>(h, field, is(sharedbox::kind_float32), lock_timeout,
                       [&](sharedbox::type_view, bytes_out b) { return sharedbox::encode_float32(value, b); });
}

int sbx_read_date(const sbx_handle *h, uint16_t field, int32_t *ordinal) {
    if (ordinal == nullptr)
        return SBX_E_RANGE;
    return read_as(h, field, is(sharedbox::kind_date), [&](sharedbox::type_view, bytes_in b) {
        return decoded(sharedbox::decode_date(b), [&](const auto &got) {
            *ordinal = static_cast<int32_t>(got.time_since_epoch().count() + sharedbox::unix_epoch_ordinal);
        });
    });
}

int sbx_write_date(sbx_handle *h, uint16_t field, int32_t ordinal, double lock_timeout) {
    return write_as<4>(h, field, is(sharedbox::kind_date), lock_timeout, [&](sharedbox::type_view, bytes_out b) {
        return sharedbox::encode_date(
            std::chrono::sys_days(std::chrono::days(std::int64_t{ordinal} - sharedbox::unix_epoch_ordinal)), b);
    });
}

int sbx_read_time(const sbx_handle *h, uint16_t field, sbx_time *out) {
    if (out == nullptr)
        return SBX_E_RANGE;
    return read_as(h, field, is(sharedbox::kind_time), [&](sharedbox::type_view, bytes_in b) {
        return decoded(sharedbox::decode_time(b), [&](const auto &got) {
            *out = {got.of_day.count(), got.offset, static_cast<uint8_t>(got.naive),
                    static_cast<uint8_t>(got.fold)};
        });
    });
}

int sbx_write_time(sbx_handle *h, uint16_t field, const sbx_time *value, double lock_timeout) {
    if (value == nullptr)
        return SBX_E_RANGE;
    return write_as<16>(h, field, is(sharedbox::kind_time), lock_timeout, [&](sharedbox::type_view, bytes_out b) {
        return sharedbox::encode_time(
            {std::chrono::microseconds(value->micros), value->offset_minutes, value->naive != 0, value->fold != 0},
            b);
    });
}

int sbx_read_datetime(const sbx_handle *h, uint16_t field, sbx_datetime *out) {
    if (out == nullptr)
        return SBX_E_RANGE;
    return read_as(h, field, is(sharedbox::kind_datetime), [&](sharedbox::type_view, bytes_in b) {
        return decoded(sharedbox::decode_datetime(b), [&](const auto &got) {
            *out = {got.micros, got.offset, static_cast<uint8_t>(got.naive), static_cast<uint8_t>(got.fold)};
        });
    });
}

int sbx_write_datetime(sbx_handle *h, uint16_t field, const sbx_datetime *value, double lock_timeout) {
    if (value == nullptr)
        return SBX_E_RANGE;
    return write_as<16>(h, field, is(sharedbox::kind_datetime), lock_timeout,
                        [&](sharedbox::type_view, bytes_out b) {
                            return sharedbox::encode_datetime(
                                {value->micros, value->offset_minutes, value->naive != 0, value->fold != 0}, b);
                        });
}

int sbx_read_timedelta(const sbx_handle *h, uint16_t field, sbx_timedelta *out) {
    if (out == nullptr)
        return SBX_E_RANGE;
    return read_as(h, field, is(sharedbox::kind_timedelta), [&](sharedbox::type_view, bytes_in b) {
        return decoded(sharedbox::decode_timedelta(b),
                       [&](const auto &got) { *out = {got.days, got.seconds, got.microseconds}; });
    });
}

int sbx_write_timedelta(sbx_handle *h, uint16_t field, const sbx_timedelta *value, double lock_timeout) {
    if (value == nullptr)
        return SBX_E_RANGE;
    return write_as<12>(
        h, field, is(sharedbox::kind_timedelta), lock_timeout, [&](sharedbox::type_view, bytes_out b) {
            return sharedbox::encode_timedelta({value->days, value->seconds, value->microseconds}, b);
        });
}

int sbx_read_uuid(const sbx_handle *h, uint16_t field, uint8_t out[16]) {
    if (out == nullptr)
        return SBX_E_RANGE;
    return read_as(h, field, is(sharedbox::kind_uuid), [&](sharedbox::type_view, bytes_in b) {
        return decoded(sharedbox::decode_uuid(b), [&](const auto &got) { std::memcpy(out, got.data(), 16); });
    });
}

int sbx_write_uuid(sbx_handle *h, uint16_t field, const uint8_t value[16], double lock_timeout) {
    if (value == nullptr)
        return SBX_E_RANGE;
    return write_as<16>(h, field, is(sharedbox::kind_uuid), lock_timeout, [&](sharedbox::type_view, bytes_out b) {
        std::array<std::byte, 16> raw;
        std::memcpy(raw.data(), value, 16);
        return sharedbox::encode_uuid(raw, b);
    });
}

int sbx_read_position(const sbx_handle *h, uint16_t field, uint16_t *position) {
    if (position == nullptr)
        return SBX_E_RANGE;
    return read_as(h, field, positioned, [&](sharedbox::type_view t, bytes_in b) {
        return decoded(sharedbox::decode_position(t, b), [&](std::uint16_t got) { *position = got; });
    });
}

int sbx_write_position(sbx_handle *h, uint16_t field, uint16_t position, double lock_timeout) {
    return write_as<2>(h, field, positioned, lock_timeout, [&](sharedbox::type_view t, bytes_out b) {
        return sharedbox::encode_position(t, position, b);
    });
}

int sbx_read_flag(const sbx_handle *h, uint16_t field, uint64_t *bits) {
    if (bits == nullptr)
        return SBX_E_RANGE;
    return read_as(h, field, is(sharedbox::kind_flag), [&](sharedbox::type_view, bytes_in b) {
        return decoded(sharedbox::decode_flag(b), [&](std::uint64_t got) { *bits = got; });
    });
}

int sbx_write_flag(sbx_handle *h, uint16_t field, uint64_t bits, double lock_timeout) {
    return write_as<8>(h, field, is(sharedbox::kind_flag), lock_timeout,
                       [&](sharedbox::type_view, bytes_out b) { return sharedbox::encode_flag(bits, b); });
}

int sbx_read_present(const sbx_handle *h, uint16_t field, int *present) {
    if (present == nullptr)
        return SBX_E_RANGE;
    return read_as(h, field, is(sharedbox::kind_optional), [&](sharedbox::type_view, bytes_in b) {
        return decoded(sharedbox::decode_present(b), [&](const auto &got) { *present = got ? 1 : 0; });
    });
}

int sbx_set_add(const sbx_handle *h, uint16_t field, void *bytes, size_t size, const void *element, int *added) {
    const auto at = bounded_args_of(h, field, sharedbox::kind_set, bytes, element);
    if (!at || added == nullptr)
        return SBX_E_RANGE;
    return decoded(sharedbox::set_add(bytes_out(static_cast<std::byte *>(bytes), size), at->type, at->item),
                   [&](bool got) { *added = got ? 1 : 0; });
}

int sbx_set_contains(const sbx_handle *h, uint16_t field, const void *bytes, size_t size, const void *element,
                     int *found) {
    const auto at = bounded_args_of(h, field, sharedbox::kind_set, bytes, element);
    if (!at || found == nullptr)
        return SBX_E_RANGE;
    return decoded(
        sharedbox::set_contains(bytes_in(static_cast<const std::byte *>(bytes), size), at->type, at->item),
        [&](bool got) { *found = got ? 1 : 0; });
}

int sbx_set_erase(const sbx_handle *h, uint16_t field, void *bytes, size_t size, const void *element,
                  int *erased) {
    const auto at = bounded_args_of(h, field, sharedbox::kind_set, bytes, element);
    if (!at || erased == nullptr)
        return SBX_E_RANGE;
    return decoded(sharedbox::set_erase(bytes_out(static_cast<std::byte *>(bytes), size), at->type, at->item),
                   [&](bool got) { *erased = got ? 1 : 0; });
}

int sbx_dict_put(const sbx_handle *h, uint16_t field, void *bytes, size_t size, const void *key,
                 const void *value) {
    const auto at = bounded_args_of(h, field, sharedbox::kind_dict, bytes, key);
    if (!at || value == nullptr)
        return SBX_E_RANGE;
    const bytes_in stored(static_cast<const std::byte *>(value), at->type.member(1).size());
    const auto put =
        sharedbox::dict_put(bytes_out(static_cast<std::byte *>(bytes), size), at->type, at->item, stored);
    return put ? SBX_OK : static_cast<int>(put.error().code);
}

int sbx_dict_find(const sbx_handle *h, uint16_t field, const void *bytes, size_t size, const void *key,
                  size_t *slot, int *found) {
    const auto at = bounded_args_of(h, field, sharedbox::kind_dict, bytes, key);
    if (!at || found == nullptr)
        return SBX_E_RANGE;
    return decoded(sharedbox::dict_find(bytes_in(static_cast<const std::byte *>(bytes), size), at->type, at->item),
                   [&](const std::optional<std::size_t> &got) {
                       *found = got ? 1 : 0;
                       if (got && slot != nullptr)
                           *slot = *got;
                   });
}

int sbx_dict_erase(const sbx_handle *h, uint16_t field, void *bytes, size_t size, const void *key, int *erased) {
    const auto at = bounded_args_of(h, field, sharedbox::kind_dict, bytes, key);
    if (!at || erased == nullptr)
        return SBX_E_RANGE;
    return decoded(sharedbox::dict_erase(bytes_out(static_cast<std::byte *>(bytes), size), at->type, at->item),
                   [&](bool got) { *erased = got ? 1 : 0; });
}

uint64_t sbx_metadata_head(const sbx_handle *h) {
    const sharedbox::handle *owner = owned(h);
    return owner == nullptr ? 0 : owner->metadata_head();
}

int sbx_read_metadata(const sbx_handle *h, uint64_t version, void *out, size_t cap, size_t *len) {
    const sharedbox::handle *owner = owned(h);
    if (owner == nullptr || (out == nullptr && cap > 0))
        return SBX_E_RANGE;
    const auto read = owner->read_metadata(version, {static_cast<std::byte *>(out), cap});
    if (read) {
        if (len != nullptr)
            *len = *read;
        return SBX_OK;
    }
    if (read.error().code == sharedbox::status::range && len != nullptr) {
        const auto needed = owner->metadata_length(version);
        if (!needed)
            return static_cast<int>(needed.error().code);
        *len = *needed;
    }
    return static_cast<int>(read.error().code);
}

int sbx_add_metadata(sbx_handle *h, const void *doc, size_t len, double lock_timeout, uint64_t *version) {
    sharedbox::handle *owner = owned(h);
    if (owner == nullptr || (doc == nullptr && len > 0))
        return SBX_E_RANGE;
    const auto added =
        owner->add_metadata({static_cast<const std::byte *>(doc), len}, sharedbox::seconds(lock_timeout));
    if (!added)
        return static_cast<int>(added.error().code);
    if (version != nullptr)
        *version = *added;
    return SBX_OK;
}

void sbx_release(sbx_handle *h) {
    if (h != nullptr && h->release != nullptr)
        h->release(h);
}

} // extern "C"
