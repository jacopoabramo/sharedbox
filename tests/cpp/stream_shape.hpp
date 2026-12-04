// The offsets of a stream's fixed parts, which its header does not store.
#pragma once

#include <sharedbox/sharedbox.hpp>

inline sharedbox::detail::stream_shape shape_of(const sharedbox::stream_header &h) {
    sharedbox::detail::stream_shape shape;
    sharedbox::detail::stream_shape_of(h.capacity, h.slot_size, h.max_readers, h.types_size, shape);
    return shape;
}
