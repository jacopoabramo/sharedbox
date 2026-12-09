#include "types.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>

#include "collection.hpp"
#include "dict.hpp"
#include "scalars.hpp"
#include "set.hpp"

namespace sharedbox {
namespace {

// Item i of a description's Python tuple, borrowed; invalid_argument if the tuple has another shape.
PyObject *item(const nb::object &info, Py_ssize_t i) {
    if (!PyTuple_Check(info.ptr()) || PyTuple_Size(info.ptr()) <= i)
        throw std::invalid_argument("the Python data of a description has the wrong shape");
    return PyTuple_GetItem(info.ptr(), i);
}

std::string type_name(PyObject *type) {
    const nb::object name = nb::handle(type).attr("__qualname__");
    return nb::borrow<nb::str>(name).c_str();
}

[[noreturn]] void wrong(const std::string &where, const std::string &expected, PyObject *value) {
    raise(PyExc_TypeError,
          where + " expects " + expected + ", got " + type_name(reinterpret_cast<PyObject *>(Py_TYPE(value))));
}

enum class family { none, boolean, integer, real, complex, time };

// The family of number a union value belongs to. A subclass of int, such as an IntEnum, has none, so a
// union picks its member by the accepts order as 0.6 did.
family value_family(PyObject *value) {
    if (PyBool_Check(value) || scalars::is_numpy_bool(value))
        return family::boolean;
    if (PyLong_Check(value) && !PyLong_CheckExact(value))
        return family::none;
    if (scalars::is_integer(value))
        return family::integer;
    if (scalars::is_real(value))
        return family::real;
    if (scalars::is_complex(value))
        return family::complex;
    if (scalars::accepts(kind_datetime64, value))
        return family::time;
    return family::none;
}

family kind_family(std::uint32_t kind) {
    switch (kind) {
    case kind_bool:
        return family::boolean;
    case kind_int:
    case kind_int8:
    case kind_int16:
    case kind_int32:
    case kind_uint8:
    case kind_uint16:
    case kind_uint32:
    case kind_uint64:
        return family::integer;
    case kind_float:
    case kind_float16:
    case kind_float32:
        return family::real;
    case kind_complex:
    case kind_complex64:
        return family::complex;
    case kind_datetime64:
        return family::time;
    default:
        return family::none;
    }
}

// A fixed-size kind that scalars encodes and decodes.
bool is_scalar(std::uint32_t kind) {
    return kind >= kind_complex && kind <= kind_datetime64 && kind != kind_decimal;
}

// The position of value among a literal's values, matching type and value, so 1 and True stay apart;
// -1 if it is none of them.
int literal_position(const NodeInfo &n, PyObject *value) {
    for (std::size_t i = 0; i < n.items.size(); ++i) {
        PyObject *candidate = n.items[i];
        if (Py_TYPE(candidate) != Py_TYPE(value))
            continue;
        if (candidate == value)
            return static_cast<int>(i);
        const int equal = PyObject_RichCompareBool(candidate, value, Py_EQ);
        if (equal < 0)
            throw nb::python_error();
        if (equal == 1)
            return static_cast<int>(i);
    }
    return -1;
}

template <class T> T load(const std::byte *data) {
    T value;
    std::memcpy(&value, data, sizeof value);
    return value;
}

template <class T> void put(std::byte *out, T value) { std::memcpy(out, &value, sizeof value); }

std::uint64_t bytearray_key(std::uint32_t container, std::uint32_t member) {
    return (std::uint64_t{container} << 32) | member;
}

// Stores item, a new reference the container takes, at index of a list or tuple made a moment ago. The
// macros skip the checks a new container has no use for; the Limited API has only the functions.
void store_new_item(PyObject *container, bool is_list, std::uint32_t index, PyObject *item) noexcept {
    const auto i = static_cast<Py_ssize_t>(index);
#ifndef Py_LIMITED_API
    if (is_list)
        PyList_SET_ITEM(container, i, item);
    else
        PyTuple_SET_ITEM(container, i, item);
#else
    if (is_list)
        PyList_SetItem(container, i, item);
    else
        PyTuple_SetItem(container, i, item);
#endif
}

// The int64 stored after the value of a timed.
constexpr detail::type_ref timestamp_type{kind_int, 8, 8, 0, detail::no_node};

std::size_t timestamp_at(const detail::type_ref &value) { return (std::size_t{value.size} + 7) & ~std::size_t{7}; }

field_spec desc_of(const detail::type_ref &t) { return {0, detail::field_capacity(t), t.kind}; }

// A bool, int, float or str stored at data, as a new reference, or nullptr with a Python error set.
PyObject *decode_plain(const detail::type_ref &t, const std::byte *data, const std::string &name) {
    switch (t.kind) {
    case kind_bool: {
        const auto bit = load<std::uint8_t>(data);
        if (bit > 1)
            corrupt(name);
        return Py_NewRef(bit ? Py_True : Py_False);
    }
    case kind_int:
        return PyLong_FromLongLong(load<long long>(data));
    case kind_float:
        return PyFloat_FromDouble(load<double>(data));
    default: {
        const auto length = load<std::uint32_t>(data);
        if (length > t.capacity)
            corrupt(name);
        return PyUnicode_DecodeUTF8(reinterpret_cast<const char *>(data + 4), length, "replace");
    }
    }
}

// The elements of a list, set or dict value, taken once: another thread changing the value while it is
// encoded, or while the write waits for the lock on the free-threaded build, cannot change what is stored.
nb::object snapshot(PyObject *value, std::uint8_t kind) {
    PyObject *items = kind == kind_dict ? PyMapping_Items(value) : PySequence_Tuple(value);
    if (items == nullptr)
        throw nb::python_error();
    return nb::steal(items);
}

Py_ssize_t length_of(PyObject *items) { return PyList_Check(items) ? PyList_Size(items) : PyTuple_Size(items); }

// Whether value is a numpy array of ml_dtypes' bfloat16, which has a uint16 view but no DLPack export.
bool numpy_bfloat16(PyObject *value) {
    const nb::object dtype = nb::getattr(value, "dtype", nb::none());
    const nb::object name = nb::getattr(dtype, "name", nb::none());
    return PyUnicode_Check(name.ptr()) && PyUnicode_CompareWithASCIIString(name.ptr(), "bfloat16") == 0;
}

std::string dtype_text(const nb::dlpack::dtype &dtype) {
    static constexpr const char *codes[] = {"int", "uint", "float", "opaque", "bfloat", "complex"};
    if (dtype.code == 6)
        return "bool";
    const std::string base = dtype.code < 6 ? codes[dtype.code] : "code " + std::to_string(dtype.code) + " ";
    return base + std::to_string(dtype.bits);
}

template <class Dim> std::string shape_text(std::size_t ndim, Dim dim) {
    std::string text = "(";
    for (std::size_t i = 0; i < ndim; ++i)
        text += (i == 0 ? "" : ", ") + std::to_string(dim(i));
    return text + (ndim == 1 ? ",)" : ")");
}

template <class Max, class Dim>
[[noreturn]] void refuse_max_shape(const std::string &name, std::size_t max_ndim, Max max, std::size_t ndim,
                                   Dim dim) {
    raise(PyExc_ValueError, name + " holds an array of at most MaxShape" + shape_text(max_ndim, max) +
                                "; the value has shape " + shape_text(ndim, dim));
}

// Whether the array's elements lie in C order with no gaps, so one memcpy copies it.
bool contiguous(const nb::ndarray<nb::ro> &view) {
    std::int64_t expected = 1;
    for (std::size_t i = view.ndim(); i-- > 0;) {
        if (view.shape(i) != 1 && view.stride(i) != expected)
            return false;
        expected *= static_cast<std::int64_t>(view.shape(i));
    }
    return true;
}

// Whether the elements view reads lie in [out, out + size), in any order.
bool overlaps(const nb::ndarray<nb::ro> &view, const std::byte *out, std::size_t size) {
    std::int64_t low = 0;
    std::int64_t high = 0;
    for (std::size_t i = 0; i < view.ndim(); ++i) {
        if (view.shape(i) == 0)
            return false;
        const std::int64_t reach = (static_cast<std::int64_t>(view.shape(i)) - 1) * view.stride(i);
        (reach < 0 ? low : high) += reach;
    }
    const auto item = static_cast<std::int64_t>(view.itemsize());
    const auto base = reinterpret_cast<std::intptr_t>(view.data());
    const auto start = reinterpret_cast<std::intptr_t>(out);
    return base + low * item < start + static_cast<std::intptr_t>(size) && start < base + (high + 1) * item;
}

// Raises the TypeError for an out that cannot be filled, naming why: it is not an array, its memory is not
// the CPU's, it has gaps, or it is read-only.
[[noreturn]] void refuse_out(const std::string &name, nb::handle out) {
    nb::ndarray<nb::ro> any;
    if (!nb::try_cast(out, any, false))
        wrong(name, "an array with __dlpack__ or the buffer protocol as out", out.ptr());
    if (any.device_type() != nb::device::cpu::value)
        raise(PyExc_TypeError, name + ": out is not in CPU memory");
    if (!contiguous(any))
        raise(PyExc_TypeError, name + ": out is not C-contiguous");
    raise(PyExc_TypeError, name + ": out is read-only");
}

// Copies an array view into out, gathering a strided one in C order.
void gather(const nb::ndarray<nb::ro> &view, std::byte *out) {
    const std::size_t item = view.itemsize();
    const auto *base = static_cast<const std::byte *>(view.data());
    if (contiguous(view)) {
        std::memcpy(out, base, view.nbytes());
        return;
    }
    std::size_t index[8] = {};
    const std::size_t total = view.size();
    for (std::size_t k = 0; k < total; ++k) {
        std::int64_t at = 0;
        for (std::size_t i = 0; i < view.ndim(); ++i)
            at += static_cast<std::int64_t>(index[i]) * view.stride(i);
        std::memcpy(out + k * item, base + at * static_cast<std::int64_t>(item), item);
        for (std::size_t i = view.ndim(); i-- > 0;) {
            if (++index[i] < view.shape(i))
                break;
            index[i] = 0;
        }
    }
}

PyObject *at(PyObject *items, Py_ssize_t i) {
    return PyList_Check(items) ? PyList_GetItem(items, i) : PyTuple_GetItem(items, i);
}

} // namespace

void corrupt(const std::string &where) {
    raise(PyExc_ValueError, where + ": the stored value is not one Python can hold");
}

const Types &need(const Types *types, std::uint32_t index) {
    if (types == nullptr)
        raise(PyExc_TypeError,
              "field " + std::to_string(index) + " has a kind above 5, which needs the class's Types to convert");
    return *types;
}

Types::Types(const std::vector<std::tuple<std::uint32_t, std::uint32_t, std::uint32_t>> &fields,
             std::vector<std::string> labels, std::string table, const nb::dict &info,
             const std::vector<std::pair<std::int64_t, std::uint32_t>> &bytearrays,
             const std::vector<std::uint32_t> &reusable, const std::vector<Convert> &converts)
    : labels_(std::move(labels)), table_(std::move(table)),
      collection_type_(reinterpret_cast<PyTypeObject *>(nb::type<NativeCollection>().ptr())),
      set_type_(reinterpret_cast<PyTypeObject *>(nb::type<NativeSet>().ptr())),
      dict_type_(reinterpret_cast<PyTypeObject *>(nb::type<NativeDict>().ptr())) {
    check_names(labels_, fields.size());
    std::vector<stored_field> entries;
    entries.reserve(fields.size());
    for (const auto &[offset, capacity, kind] : fields) {
        if (kind > 255)
            throw std::invalid_argument("a field's kind is out of range");
        entries.push_back(detail::stored_entry({offset, capacity, static_cast<std::uint8_t>(kind)}));
    }
    const auto *bytes = reinterpret_cast<const std::byte *>(table_.data());
    if (tree_.parse_filling({bytes, table_.size()}, entries) != status::ok)
        throw std::invalid_argument("the description table does not pass the layout's checks");
    for (std::size_t i = 0; i < fields.size(); ++i)
        if (tree_.holds_unknown(tree_.field(static_cast<std::uint16_t>(i))))
            throw std::invalid_argument("field " + std::to_string(i) + " holds a kind this version does not know");
    nodes_.resize(tree_.node_count());
    for (std::uint32_t n = 0; n < tree_.node_count(); ++n) {
        const detail::type_node &node = tree_.node(n);
        const nb::object at = nb::int_(node.at);
        nb::object item = nb::none();
        if (info.contains(at))
            item = info[at];
        std::uint8_t kind = 0;
        std::memcpy(&kind, bytes + node.at, 1);
        max_arrays_ = max_arrays_ || kind == kind_max_array;
        prepare(n, kind, std::move(item));
    }
    const auto node_at = [&](std::int64_t offset, const char *list) {
        for (std::uint32_t n = 0; n < tree_.node_count(); ++n)
            if (tree_.node(n).at == static_cast<std::uint64_t>(offset))
                return n;
        throw std::invalid_argument(std::string(list) + " names no description at offset " +
                                    std::to_string(offset));
    };
    via_types_.resize(fields.size());
    for (const auto &[offset, member] : bytearrays) {
        const std::uint32_t container = offset >= 0 ? node_at(offset, "bytearrays") : field_container;
        if (offset < 0) {
            check_index(member, fields.size());
            via_types_[member] = true;
        }
        bytearrays_.push_back(bytearray_key(container, member));
    }
    std::sort(bytearrays_.begin(), bytearrays_.end());
    for (const auto &[offset, member, read_as, write_as] : converts) {
        const detail::type_ref *t = nullptr;
        if (offset < 0) {
            check_index(member, fields.size());
            via_types_[member] = true;
            t = &tree_.field(static_cast<std::uint16_t>(member));
        } else {
            const detail::type_node &node = tree_.node(node_at(offset, "converts"));
            if (member >= node.count)
                throw std::invalid_argument("converts names a member past its description's count");
            t = &tree_.member(node.members + member).type;
        }
        // Only a fixed-size kind above ref is always encoded here, so only it can take a write conversion.
        if (!write_as.is_none() && (t->kind <= kind_ref || detail::fixed_capacity(t->kind) == 0))
            throw std::invalid_argument("a write conversion needs a fixed-size kind above ref");
        conversions_[t] = {read_as, write_as};
    }
    reusable_.resize(fields.size());
    for (const std::uint32_t index : reusable) {
        check_index(index, fields.size());
        reusable_[index] = true;
    }
}

const detail::type_ref &Types::field(std::uint32_t index) const {
    check_index(index, labels_.size());
    return tree_.field(static_cast<std::uint16_t>(index));
}

const stored_field &Types::entry(std::uint32_t index) const {
    check_index(index, labels_.size());
    return tree_.entry(static_cast<std::uint16_t>(index));
}

const std::string &Types::label(std::uint32_t index) const {
    check_index(index, labels_.size());
    return labels_[index];
}

bool Types::read_as_bytearray(std::uint32_t container, std::uint32_t member) const {
    return std::binary_search(bytearrays_.begin(), bytearrays_.end(), bytearray_key(container, member));
}

void Types::prepare(std::uint32_t node, std::uint8_t kind, nb::object info) {
    NodeInfo &n = nodes_[node];
    n.info = std::move(info);
    const std::uint16_t count = tree_.node(node).count;
    switch (kind) {
    case kind_enum: {
        n.cls = item(n.info, 0);
        PyObject *members = item(n.info, 1);
        if (!PyTuple_Check(members) || PyTuple_Size(members) != count)
            throw std::invalid_argument("an enum's members do not match its description");
        for (std::uint16_t i = 0; i < count; ++i) {
            n.items.push_back(PyTuple_GetItem(members, i));
            n.positions.emplace(n.items.back(), i);
        }
        break;
    }
    case kind_flag:
    case kind_timed:
        n.cls = item(n.info, 0);
        break;
    case kind_literal: {
        PyObject *values = item(n.info, 0);
        if (!PyTuple_Check(values) || PyTuple_Size(values) != count)
            throw std::invalid_argument("a literal's values do not match its description");
        for (std::uint16_t i = 0; i < count; ++i)
            n.items.push_back(PyTuple_GetItem(values, i));
        break;
    }
    case kind_union: {
        PyObject *order = item(n.info, 0);
        PyObject *exact = item(n.info, 1);
        if (!PyTuple_Check(order) || !PyTuple_Check(exact) || PyTuple_Size(order) != count ||
            PyTuple_Size(exact) != count)
            throw std::invalid_argument("a union's order and classes do not match its description");
        for (std::uint16_t i = 0; i < count; ++i) {
            const long tag = PyLong_AsLong(PyTuple_GetItem(order, i));
            if (tag == -1)
                PyErr_Clear();
            if (tag < 0 || tag >= count)
                throw std::invalid_argument("a union's order names a member it does not have");
            n.order.push_back(static_cast<std::uint8_t>(tag));
            n.items.push_back(PyTuple_GetItem(exact, i));
        }
        break;
    }
    case kind_list:
    case kind_set:
    case kind_dict: {
        n.cls = item(n.info, 0);
        PyObject *text = item(n.info, 1);
        if (!PyUnicode_Check(text))
            throw std::invalid_argument("a collection's element text is not a str");
        n.element_text = nb::borrow<nb::str>(text).c_str();
        const nb::handle base = kind == kind_list  ? nb::type<NativeCollection>()
                                : kind == kind_set ? nb::type<NativeSet>()
                                                   : nb::type<NativeDict>();
        const int stored = PyObject_IsSubclass(n.cls, base.ptr());
        if (stored < 0)
            throw nb::python_error();
        n.stored = stored == 1;
        if (n.stored && kind != kind_list)
            n.key = detail::plan_of(detail::view_of(tree_, tree_.member(tree_.node(node).members).type));
        break;
    }
    case kind_array:
    case kind_max_array:
        n.cls = item(n.info, 0);
        n.as_uint16 = item(n.info, 1) == Py_True;
        break;
    case kind_record:
    case kind_tuple: {
        n.form = static_cast<int>(PyLong_AsLong(item(n.info, 0)));
        if (n.form == -1)
            PyErr_Clear();
        n.cls = item(n.info, 1);
        PyObject *attrs = item(n.info, 2);
        PyObject *keywords = item(n.info, 3);
        PyObject *required = item(n.info, 4);
        const bool named = n.form != 2;
        if (n.form < 0 || n.form > 3 || !PyTuple_Check(attrs) || !PyTuple_Check(keywords) ||
            !PyTuple_Check(required) ||
            (named && (PyTuple_Size(attrs) != count || PyTuple_Size(keywords) != count)) ||
            (n.form == 3 && PyTuple_Size(required) != count))
            throw std::invalid_argument("a record's Python data does not match its description");
        for (Py_ssize_t i = 0; named && i < count; ++i) {
            n.attrs.push_back(PyTuple_GetItem(attrs, i));
            n.keywords.push_back(PyTuple_GetItem(keywords, i));
        }
        if (n.form == 0)
            n.by_position = item(n.info, 5) == Py_True;
        for (Py_ssize_t i = 0; n.form == 3 && i < count; ++i)
            n.required.push_back(PyTuple_GetItem(required, i) == Py_True);
        break;
    }
    default:
        break;
    }
}

namespace {

// Releases the references of held. The entries start as nullptr, so a member that fails to be made
// releases the ones before it.
struct Release {
    std::span<PyObject *> held;
    ~Release() {
        for (PyObject *p : held)
            Py_XDECREF(p);
    }
};

// The record or tuple of n built from members, one new reference each, which the tuple forms take.
nb::object make_record(const NodeInfo &n, std::span<PyObject *> members) {
    // Without keywords, a class that has no vectorcall of its own gets a tuple from CPython, which its
    // __init__ unpacks without a dict.
    if (n.form == 0 && n.by_position)
        return nb::steal(owned(PyObject_Vectorcall(n.cls, members.data(), members.size(), nullptr)));
    if (n.form == 0) {
        nb::dict kwargs;
        for (std::size_t i = 0; i < members.size(); ++i)
            kwargs[nb::handle(n.keywords[i])] = nb::handle(members[i]);
        return nb::steal(owned(PyObject_Call(n.cls, nb::tuple().ptr(), kwargs.ptr())));
    }
    nb::object items = nb::steal(owned(PyTuple_New(static_cast<Py_ssize_t>(members.size()))));
    for (std::size_t i = 0; i < members.size(); ++i)
        store_new_item(items.ptr(), false, static_cast<std::uint32_t>(i), std::exchange(members[i], nullptr));
    if (n.form == 2)
        return items;
    return nb::steal(owned(PyObject_CallObject(n.cls, items.ptr())));
}

std::uint32_t request_first_argument(const detail::type_node &node) { return node.count > node.capacity ? 1 : 0; }

} // namespace

const detail::type_node &Types::request_node(std::uint32_t index) const {
    const detail::type_ref &t = field(index);
    if (t.kind != kind_attr || (tree_.node(t.node).flags & attr_request) == 0)
        raise(PyExc_TypeError, labels_[index] + " takes no requests");
    return tree_.node(t.node);
}

std::uint32_t Types::request_arguments_size(std::uint32_t index) const {
    return request_node(index).slots - request_arguments_at;
}

std::uint32_t Types::request_result_size(std::uint32_t index) const {
    const detail::type_node &node = request_node(index);
    return node.count > node.capacity ? tree_.member(node.members).type.size : 0;
}

void Types::encode_request_arguments(std::uint32_t index, PyObject *arguments, std::span<std::byte> out) const {
    const detail::type_node &node = request_node(index);
    const std::string &label = labels_[index];
    if (!PyTuple_Check(arguments))
        wrong(label, "a tuple of arguments", arguments);
    if (static_cast<std::uint32_t>(PyTuple_Size(arguments)) != node.capacity)
        raise(PyExc_TypeError, label + " takes " + std::to_string(node.capacity) + " arguments, got " +
                                   std::to_string(PyTuple_Size(arguments)));
    if (out.size() != request_arguments_size(index))
        raise(PyExc_ValueError, label + ": the destination has the wrong size");
    std::memset(out.data(), 0, out.size());
    for (std::uint32_t i = 0; i < node.capacity; ++i) {
        const detail::type_member &m = tree_.member(node.members + request_first_argument(node) + i);
        const std::string name = label + "[" + std::to_string(i) + "]";
        encode_into(m.type, PyTuple_GetItem(arguments, static_cast<Py_ssize_t>(i)),
                    out.data() + (m.offset - request_arguments_at), {name});
    }
}

nb::tuple Types::decode_request_arguments(std::uint32_t index, std::span<const std::byte> bytes) const {
    const detail::type_ref &t = field(index);
    const detail::type_node &node = request_node(index);
    if (bytes.size() != request_arguments_size(index))
        raise(PyExc_ValueError, labels_[index] + ": the stored arguments have the wrong size");
    nb::object out = nb::steal(PyTuple_New(static_cast<Py_ssize_t>(node.capacity)));
    if (!out.is_valid())
        throw nb::python_error();
    for (std::uint32_t i = 0; i < node.capacity; ++i) {
        const std::uint32_t member = request_first_argument(node) + i;
        const detail::type_member &m = tree_.member(node.members + member);
        const std::string name = labels_[index] + "[" + std::to_string(i) + "]";
        nb::object value =
            decode_from(m.type, bytes.data() + (m.offset - request_arguments_at), t.node, member, {name});
        store_new_item(out.ptr(), false, i, value.release().ptr());
    }
    return nb::borrow<nb::tuple>(out);
}

void Types::encode_request_result(std::uint32_t index, PyObject *value, std::span<std::byte> out) const {
    const detail::type_node &node = request_node(index);
    if (node.count == node.capacity)
        return;
    if (out.size() != request_result_size(index))
        raise(PyExc_ValueError, labels_[index] + ": the destination has the wrong size");
    encode_into(tree_.member(node.members).type, value, out.data(), {labels_[index]});
}

nb::object Types::decode_request_result(std::uint32_t index, std::span<const std::byte> bytes) const {
    const detail::type_ref &t = field(index);
    const detail::type_node &node = request_node(index);
    if (node.count == node.capacity)
        return nb::none();
    if (bytes.size() != request_result_size(index))
        raise(PyExc_ValueError, labels_[index] + ": the stored result has the wrong size");
    return decode_from(tree_.member(node.members).type, bytes.data(), t.node, 0, {labels_[index]});
}

const detail::type_node &Types::attr_node(std::uint32_t index) const {
    const detail::type_ref &t = field(index);
    if (t.kind != kind_attr)
        raise(PyExc_TypeError, labels_[index] + " is not an Attr field");
    return tree_.node(t.node);
}

std::uint32_t Types::attr_value_at(std::uint32_t index) const { return attr_node(index).value_at; }

std::vector<std::byte> Types::encode_attr_parts(std::uint32_t index, std::uint8_t parts, PyObject *value,
                                                PyObject *setpoint, std::int64_t timestamp_ns) const {
    const detail::type_node &node = attr_node(index);
    if (node.value_at == detail::attr_absent)
        return {};
    std::vector<std::byte> out(field(index).size - node.value_at);
    const detail::type_member &m = tree_.member(node.members);
    const auto at = [&](std::uint32_t offset) { return out.data() + (offset - node.value_at); };
    if ((parts & publish_value) != 0)
        encode_into(m.type, value, at(m.offset), {labels_[index]});
    if ((parts & publish_timestamp) != 0)
        std::memcpy(at(m.offset + static_cast<std::uint32_t>(timestamp_at(m.type))), &timestamp_ns,
                    sizeof timestamp_ns);
    if ((parts & publish_setpoint) != 0 && node.setpoint_at != detail::attr_absent) {
        const std::string name = labels_[index] + " setpoint";
        encode_into(m.type, setpoint, at(node.setpoint_at), {name});
    }
    return out;
}

nb::object Types::decode_attr(std::uint32_t index, std::span<const std::byte> bytes) const {
    const detail::type_ref &t = field(index);
    const detail::type_node &node = tree_.node(t.node);
    nb::dict out;
    if (node.value_at == detail::attr_absent) {
        if (!bytes.empty())
            raise(PyExc_ValueError, labels_[index] + ": the stored attribute has the wrong size");
        return out;
    }
    if (bytes.size() != t.size - node.value_at)
        raise(PyExc_ValueError, labels_[index] + ": the stored attribute has the wrong size");
    const detail::type_member &m = tree_.member(node.members);
    const auto at = [&](std::uint32_t offset) { return bytes.data() + (offset - node.value_at); };
    const Where where{labels_[index]};
    out["value"] = decode_from(m.type, at(m.offset), t.node, 0, where);
    if ((node.flags & attr_settable) != 0)
        out["setpoint"] = decode_from(m.type, at(node.setpoint_at), t.node, 0, where);
    const nb::object stamp = nb::steal(
        PyLong_FromLongLong(load<long long>(at(m.offset + static_cast<std::uint32_t>(timestamp_at(m.type))))));
    if (!stamp.is_valid())
        throw nb::python_error();
    out["timestamp_ns"] = stamp;
    return out;
}

int Types::traverse(visitproc visit, void *arg) const {
    for (const NodeInfo &n : nodes_)
        Py_VISIT(n.info.ptr());
    for (const auto &[t, c] : conversions_) {
        Py_VISIT(c.read_as.ptr());
        Py_VISIT(c.write_as.ptr());
    }
    return 0;
}

void Types::clear() {
    // Swapped out and dropped on return, so code a decref runs finds this Types already cleared.
    std::vector<NodeInfo> nodes(nodes_.size());
    nodes_.swap(nodes);
    std::unordered_map<const detail::type_ref *, Conversion> conversions;
    conversions_.swap(conversions);
}

nb::object Types::through(const nb::object &f, nb::object value) {
    if (f.is_none())
        return value;
    PyObject *args[1] = {value.ptr()};
    PyObject *made = PyObject_Vectorcall(f.ptr(), args, 1, nullptr);
    return nb::steal(owned(made));
}

std::span<const std::byte> Types::encode(std::uint32_t index, PyObject *value, EncodeBuffer &buffer) const {
    const detail::type_ref &t = field(index);
    const std::string &name = labels_[index];
    if (const Conversion *c = conversion(t); c != nullptr && !c->write_as.is_none()) {
        std::byte *out = buffer.reserve(t.size);
        encode_into(t, value, out, {name});
        return {out, t.size};
    }
    if (t.kind <= kind_ref)
        return sharedbox::encode(desc_of(t), name, value, buffer);
    if (t.kind == kind_decimal) {
        const std::string text = scalars::decimal_text(value, t.capacity, name);
        std::byte *out = buffer.reserve(text.size());
        std::memcpy(out, text.data(), text.size());
        return {out, text.size()};
    }
    if (t.kind == kind_max_array) {
        // Only the shape line and the elements the shape holds are stored, so the buffer is no larger.
        const nb::ndarray<nb::ro> view = array_view(t, value, {name});
        std::byte *out = buffer.reserve(64 + view.nbytes());
        std::uint64_t line[8] = {};
        for (std::size_t i = 0; i < view.ndim(); ++i)
            line[i] = view.shape(i);
        std::memcpy(out, line, sizeof line);
        copy_array(view, out + sizeof line);
        return {out, 64 + view.nbytes()};
    }
    if (t.kind == kind_array) {
        const nb::ndarray<nb::ro> &view = buffer.keep.emplace(array_view(t, value, {name}));
        if (contiguous(view))
            return {static_cast<const std::byte *>(view.data()), t.size};
        std::byte *out = buffer.reserve(t.size);
        copy_array(view, out);
        return {out, t.size};
    }
    if (detail::is_collection(t.kind)) {
        std::byte *out = buffer.room(t.size);
        return {out, encode_collection(t, value, out, {name})};
    }
    std::byte *out = buffer.reserve(t.size);
    encode_into(t, value, out, {name});
    return {out, t.size};
}

void Types::encode_to(std::uint32_t index, PyObject *value, std::span<std::byte> out) const {
    const detail::type_ref &t = field(index);
    if (out.size() != t.size)
        raise(PyExc_ValueError, labels_[index] + ": the destination has the wrong size");
    std::vector<PendingArray> pending;
    encode_into(t, value, out.data(), {labels_[index], nullptr, &pending});
    // An array's source may lie in out, even at another array's place, so every such source is copied aside
    // before any array is written. The other bytes are already in out, read before any array was written.
    std::vector<bool> inside(pending.size());
    std::size_t total = 0;
    std::size_t aside = 0;
    for (std::size_t i = 0; i < pending.size(); ++i) {
        inside[i] = overlaps(pending[i].view, out.data(), out.size());
        total += pending[i].view.nbytes();
        aside += inside[i] ? pending[i].view.nbytes() : 0;
    }
    std::unique_ptr<std::byte[]> copies(aside == 0 ? nullptr : new std::byte[aside]);
    auto write = [&] {
        std::byte *next = copies.get();
        for (std::size_t i = 0; i < pending.size(); ++i)
            if (inside[i]) {
                gather(pending[i].view, next);
                next += pending[i].view.nbytes();
            }
        next = copies.get();
        for (std::size_t i = 0; i < pending.size(); ++i) {
            if (!inside[i]) {
                gather(pending[i].view, pending[i].out);
                continue;
            }
            std::memcpy(pending[i].out, next, pending[i].view.nbytes());
            next += pending[i].view.nbytes();
        }
    };
    if (total + aside >= detail::large_copy) {
        nb::gil_scoped_release unlocked;
        write();
    } else {
        write();
    }
}

nb::object Types::decode(std::uint32_t index, std::span<const std::byte> bytes,
                         std::unique_ptr<std::byte[]> *owned) const {
    const detail::type_ref &t = field(index);
    const std::string &name = labels_[index];
    if (t.kind == kind_attr)
        return decode_attr(index, bytes);
    if (t.kind == kind_array) {
        if (bytes.size() != t.size)
            raise(PyExc_ValueError, name + ": the stored array has the wrong size");
        return decode_array(t, bytes.data(), owned);
    }
    if (t.kind == kind_max_array) {
        // Read as its shape line and the elements in use, so it may be shorter than its size.
        // A shape above the maximum is refused by decode_max_array, which names it corrupt.
        const std::uint64_t in_use = bytes.size() < 64 ? 0 : detail::max_array_bytes(tree_, t, bytes.data());
        if (bytes.size() < 64 || bytes.size() > t.size || (in_use != UINT64_MAX && in_use > bytes.size() - 64))
            raise(PyExc_ValueError, name + ": the stored array has the wrong size");
        return decode_max_array(t, bytes.data(), owned, name);
    }
    // A list, set or dict is read as its length and the slots it uses, so it may be shorter than its size.
    const bool fits = detail::prefixed(t.kind)        ? bytes.size() <= t.capacity
                      : detail::is_collection(t.kind) ? bytes.size() <= t.size
                                                      : bytes.size() == t.size;
    if (!fits)
        raise(PyExc_ValueError, name + ": " + std::to_string(bytes.size()) +
                                    " bytes do not fit a value that takes " + std::to_string(t.size));
    if (detail::is_collection(t.kind)) {
        const auto length = bytes.size() >= 4 ? load<std::uint32_t>(bytes.data()) : 0u;
        const detail::type_node &node = tree_.node(t.node);
        if (bytes.size() < 4 || length > node.capacity ||
            bytes.size() < node.slots + std::uint64_t{length} * node.stride)
            corrupt(name);
        // A collection read as a NativeCollection, NativeSet or NativeDict takes over the read's heap buffer, as
        // an array does.
        const NodeInfo &n = nodes_[t.node];
        if (n.stored && owned != nullptr && owned->get() == bytes.data()) {
            if (t.kind == kind_list)
                return SlotStore::make<NativeCollection>(n.cls, nb::borrow(self_), t, name, std::move(*owned),
                                                         bytes.size());
            if (t.kind == kind_set)
                return SlotStore::make<NativeSet>(n.cls, nb::borrow(self_), t, name, std::move(*owned),
                                                  bytes.size());
            return SlotStore::make<NativeDict>(n.cls, nb::borrow(self_), t, name, std::move(*owned), bytes.size());
        }
    }
    if (t.kind <= kind_ref) {
        if (t.kind == kind_bytes && field_is_bytearray(index))
            return nb::steal(PyByteArray_FromStringAndSize(reinterpret_cast<const char *>(bytes.data()),
                                                           static_cast<Py_ssize_t>(bytes.size())));
        PyObject *value =
            sharedbox::decode(desc_of(t), reinterpret_cast<const char *>(bytes.data()), bytes.size());
        if (value == nullptr)
            throw nb::python_error();
        if (const Conversion *c = conversion(t))
            return through(c->read_as, nb::steal(value));
        return nb::steal(value);
    }
    if (t.kind == kind_decimal) {
        PyObject *value = scalars::decode(kind_decimal, bytes, name);
        if (value == nullptr)
            throw nb::python_error();
        if (const Conversion *c = conversion(t))
            return through(c->read_as, nb::steal(value));
        return nb::steal(value);
    }
    return decode_from(t, bytes.data(), field_container, index, {name});
}

PyObject *Types::element_annotation(const detail::type_ref &t) const { return item(nodes_[t.node].info, 2); }

std::size_t Types::encode_collection(const detail::type_ref &t, PyObject *value, std::byte *out,
                                     const Where &where) const {
    const SlotStore *stored = nullptr;
    if (t.kind == kind_list && PyObject_TypeCheck(value, collection_type_))
        stored = nb::inst_ptr<NativeCollection>(value);
    else if (t.kind == kind_set && PyObject_TypeCheck(value, set_type_))
        stored = nb::inst_ptr<NativeSet>(value);
    else if (t.kind == kind_dict && PyObject_TypeCheck(value, dict_type_))
        stored = nb::inst_ptr<NativeDict>(value);
    if (stored != nullptr) {
        if (!nb::inst_ready(value))
            raise(PyExc_TypeError, where.name + " got a " +
                                       type_name(reinterpret_cast<PyObject *>(Py_TYPE(value))) +
                                       " that was never built");
        if (stored->has_elements(nodes_[t.node].element_text, element_annotation(t)))
            return stored->copy_to(out, tree_.node(t.node).capacity, where.name);
    }
    if (!accepts(t, value))
        wrong(where.name, t.kind == kind_dict ? "a mapping" : t.kind == kind_set ? "a set" : "a sequence", value);
    const detail::type_node &node = tree_.node(t.node);
    const nb::object items = snapshot(value, t.kind);
    const Py_ssize_t length = length_of(items.ptr());
    if (length > static_cast<Py_ssize_t>(node.capacity))
        raise(PyExc_ValueError, where.name + " holds at most " + std::to_string(node.capacity) +
                                    " elements; the value has " + std::to_string(length));
    // out may hold anything: an older value in a stream slot, or memory never written. So the bytes in use
    // are zeroed first, and what an element leaves unwritten, such as padding, reads as zero. Set elements
    // and dict keys are compared by their bytes, and the bytes of a list are compared to detect a change.
    std::memset(out, 0, node.slots + static_cast<std::size_t>(length) * node.stride);
    put(out, static_cast<std::uint32_t>(length));
    const detail::type_member &first = tree_.member(node.members);
    for (Py_ssize_t i = 0; i < length; ++i) {
        std::byte *slot = out + node.slots + static_cast<std::size_t>(i) * node.stride;
        PyObject *element = at(items.ptr(), i);
        if (t.kind != kind_dict) {
            encode_into(first.type, element, slot, where);
            continue;
        }
        const detail::type_member &value_member = tree_.member(node.members + 1);
        if (!PyTuple_Check(element) || PyTuple_Size(element) != 2)
            wrong(where.name, "a mapping whose items() are (key, value) pairs", value);
        encode_into(first.type, PyTuple_GetItem(element, 0), slot, where);
        encode_into(value_member.type, PyTuple_GetItem(element, 1), slot + value_member.offset, where);
    }
    return node.slots + static_cast<std::size_t>(length) * node.stride;
}

void Types::encode_into(const detail::type_ref &t, PyObject *value, std::byte *out, const Where &where) const {
    if (const Conversion *c = conversion(t); c != nullptr && !c->write_as.is_none()) [[unlikely]]
        return encode_converted(*c, t, value, out, where);
    encode_plain(t, value, out, where);
}

void Types::encode_converted(const Conversion &c, const detail::type_ref &t, PyObject *value, std::byte *out,
                             const Where &where) const {
    nb::object converted;
    try {
        converted = through(c.write_as, nb::borrow(value));
    } catch (nb::python_error &error) {
        // The conversion's message starts with a verb; the field's name goes in front of it.
        if (!error.matches(PyExc_TypeError) && !error.matches(PyExc_OverflowError))
            throw;
        raise(error.type().ptr(), where.name + " " + nb::str(error.value()).c_str());
    }
    encode_plain(t, converted.ptr(), out, where);
}

void Types::encode_plain(const detail::type_ref &t, PyObject *value, std::byte *out, const Where &where) const {
    if (t.kind <= kind_bytes) {
        EncodeBuffer scratch;
        const std::span<const std::byte> bytes = sharedbox::encode(desc_of(t), where.name, value, scratch);
        if (detail::prefixed(t.kind)) {
            put(out, static_cast<std::uint32_t>(bytes.size()));
            out += 4;
        }
        if (!bytes.empty())
            std::memcpy(out, bytes.data(), bytes.size());
        return;
    }
    if (is_scalar(t.kind)) {
        scalars::encode(t.kind, value, {out, t.size}, where.name);
        return;
    }
    if (t.kind == kind_decimal) {
        const std::string text = scalars::decimal_text(value, t.capacity, where.name);
        put(out, static_cast<std::uint32_t>(text.size()));
        if (!text.empty())
            std::memcpy(out + 4, text.data(), text.size());
        return;
    }
    const NodeInfo &n = nodes_[t.node];
    switch (t.kind) {
    case kind_enum: {
        if (reinterpret_cast<PyObject *>(Py_TYPE(value)) != n.cls)
            wrong(where.name, "a " + type_name(n.cls) + " member", value);
        // A class with _missing_ can build a value of its own type that is not one of its members.
        const auto found = n.positions.find(value);
        if (found == n.positions.end())
            raise(PyExc_ValueError, where.name + ": the value is not one of the members of " + type_name(n.cls));
        put(out, found->second);
        return;
    }
    case kind_flag: {
        if (!instance(value, n.cls))
            wrong(where.name, "a " + type_name(n.cls), value);
        const nb::object number = nb::handle(value).attr("value");
        const unsigned long long bits = PyLong_AsUnsignedLongLong(number.ptr());
        if (bits == static_cast<unsigned long long>(-1) && PyErr_Occurred()) {
            PyErr_Clear();
            raise(PyExc_ValueError, where.name + " holds flag bits of 0 to 2**64 - 1; the value's do not fit");
        }
        put(out, static_cast<std::uint64_t>(bits));
        return;
    }
    case kind_literal: {
        const int position = literal_position(n, value);
        if (position < 0) {
            const nb::object shown = nb::steal(PyObject_Repr(value));
            raise(PyExc_ValueError, where.name + " expects one of its Literal values, got " +
                                        std::string(nb::borrow<nb::str>(shown).c_str()));
        }
        put(out, static_cast<std::uint16_t>(position));
        return;
    }
    case kind_optional: {
        const detail::type_member &inner = tree_.member(tree_.node(t.node).members);
        // out may hold an older value, as a stream slot does, so absence is written, not assumed.
        if (value == Py_None) {
            out[0] = std::byte{0};
            return;
        }
        out[0] = std::byte{1};
        encode_into(inner.type, value, out + inner.offset, where);
        return;
    }
    case kind_union: {
        const detail::type_node &node = tree_.node(t.node);
        int chosen = -1;
        for (const std::uint8_t tag : n.order)
            if (n.items[tag] != Py_None && reinterpret_cast<PyObject *>(Py_TYPE(value)) == n.items[tag]) {
                chosen = tag;
                break;
            }
        // A number goes to the first member of its own family, which raises OverflowError if it does not
        // fit, rather than to a wider member of another family.
        if (chosen < 0) {
            const family f = value_family(value);
            for (std::uint32_t tag = 0; f != family::none && tag < node.count; ++tag)
                if (kind_family(tree_.member(node.members + tag).type.kind) == f) {
                    chosen = static_cast<int>(tag);
                    break;
                }
        }
        for (std::size_t k = 0; chosen < 0 && k < n.order.size(); ++k)
            if (accepts(tree_.member(node.members + n.order[k]).type, value))
                chosen = n.order[k];
        if (chosen < 0)
            wrong(where.name, "a value of one of its union's types", value);
        const detail::type_member &m = tree_.member(node.members + static_cast<std::uint32_t>(chosen));
        out[0] = static_cast<std::byte>(chosen);
        encode_into(m.type, value, out + m.offset, where);
        return;
    }
    case kind_timed: {
        if (!instance(value, n.cls) || PyTuple_Size(value) != 2)
            wrong(where.name, "a " + type_name(n.cls), value);
        const detail::type_member &inner = tree_.member(tree_.node(t.node).members);
        encode_into(inner.type, PyTuple_GetItem(value, 0), out + inner.offset, where);
        encode_plain(timestamp_type, PyTuple_GetItem(value, 1), out + timestamp_at(inner.type), where);
        return;
    }
    case kind_attr: {
        if (!PyDict_Check(value))
            wrong(where.name, "a dict of the attribute's parts", value);
        const detail::type_node &node = tree_.node(t.node);
        const detail::type_member &m = tree_.member(node.members);
        PyObject *given = PyDict_GetItemString(value, "value");
        PyObject *given_setpoint = PyDict_GetItemString(value, "setpoint");
        if (PyDict_Size(value) != (given != nullptr) + (given_setpoint != nullptr) ||
            (given != nullptr && node.value_at == detail::attr_absent) ||
            (given_setpoint != nullptr && node.setpoint_at == detail::attr_absent))
            raise(PyExc_TypeError, where.name + " takes only the parts the attribute has");
        if (given != nullptr)
            encode_into(m.type, given, out + m.offset, where);
        if (given_setpoint != nullptr) {
            const std::string name = where.name + " setpoint";
            encode_into(m.type, given_setpoint, out + node.setpoint_at, {name});
        }
        return;
    }
    case kind_list:
    case kind_set:
    case kind_dict:
        encode_collection(t, value, out, where);
        return;
    case kind_max_array: {
        const nb::ndarray<nb::ro> view = array_view(t, value, where);
        std::uint64_t line[8] = {};
        for (std::size_t i = 0; i < view.ndim(); ++i)
            line[i] = view.shape(i);
        // No array views a shape line, so writing it now cannot change the source of one still pending.
        std::memcpy(out, line, sizeof line);
        std::byte *elements = out + sizeof line;
        // A view of a reserved stream slot that starts at the elements already is its destination.
        if (static_cast<const std::byte *>(view.data()) == elements && contiguous(view))
            return;
        if (where.pending != nullptr)
            where.pending->push_back({view, elements});
        else
            copy_array(view, elements);
        return;
    }
    case kind_array: {
        const nb::ndarray<nb::ro> view = array_view(t, value, where);
        // The arrays of a reserved stream slot already are their destination.
        if (static_cast<const std::byte *>(view.data()) == out && contiguous(view))
            return;
        if (where.pending != nullptr)
            where.pending->push_back({view, out});
        else
            copy_array(view, out);
        return;
    }
    case kind_record:
    case kind_tuple: {
        const detail::type_node &node = tree_.node(t.node);
        auto member = [&](std::uint32_t i) -> const detail::type_member & {
            return tree_.member(node.members + i);
        };
        if (n.form == 3) {
            if (!scalars::is_mapping(value))
                wrong(where.name, "a mapping with the TypedDict's keys", value);
            const nb::object keys = nb::steal(PyMapping_Keys(value));
            if (!keys.is_valid())
                throw nb::python_error();
            for (nb::handle key : nb::borrow<nb::list>(keys))
                if (std::find_if(n.attrs.begin(), n.attrs.end(), [&](PyObject *a) {
                        return PyUnicode_Check(key.ptr()) && PyUnicode_Compare(a, key.ptr()) == 0;
                    }) == n.attrs.end()) {
                    const nb::object shown = nb::steal(PyObject_Repr(key.ptr()));
                    raise(PyExc_TypeError, where.name + " has no key " + nb::borrow<nb::str>(shown).c_str());
                }
            for (std::uint32_t i = 0; i < node.count; ++i) {
                // Absence is decided from the keys, since GetItem on a defaultdict would insert the key.
                const int has = PySequence_Contains(keys.ptr(), n.attrs[i]);
                if (has < 0)
                    throw nb::python_error();
                nb::object v = has == 1 ? nb::steal(PyObject_GetItem(value, n.attrs[i])) : nb::object();
                if (has == 1 && !v.is_valid())
                    throw nb::python_error();
                if (has == 0) {
                    if (n.required[i])
                        raise(PyExc_TypeError, where.name + " needs key '" +
                                                   std::string(nb::borrow<nb::str>(n.attrs[i]).c_str()) + "'");
                    out[member(i).offset] = std::byte{0};
                    continue;
                }
                const detail::type_member &m = member(i);
                if (n.required[i]) {
                    encode_into(m.type, v.ptr(), out + m.offset, where);
                } else {
                    // A key that may be missing is an optional whose presence byte says it was there, so a None
                    // value under it stays a None value.
                    const detail::type_member &inner = tree_.member(tree_.node(m.type.node).members);
                    out[m.offset] = std::byte{1};
                    encode_into(inner.type, v.ptr(), out + m.offset + inner.offset, where);
                }
            }
            return;
        }
        if (n.form == 2 ? !PyTuple_Check(value) : !instance(value, n.cls))
            wrong(where.name, n.form == 2 ? std::string("a tuple") : "a " + type_name(n.cls), value);
        if (n.form != 0 && PyTuple_Size(value) != node.count)
            raise(PyExc_ValueError, where.name + " holds a tuple of " + std::to_string(node.count) +
                                        " items; the value has " + std::to_string(PyTuple_Size(value)));
        for (std::uint32_t i = 0; i < node.count; ++i) {
            const nb::object v = n.form == 0 ? nb::steal(PyObject_GetAttr(value, n.attrs[i]))
                                             : nb::borrow(PyTuple_GetItem(value, static_cast<Py_ssize_t>(i)));
            if (!v.is_valid())
                throw nb::python_error();
            encode_into(member(i).type, v.ptr(), out + member(i).offset, where);
        }
        return;
    }
    default:
        raise(PyExc_TypeError,
              where.name + ": values of kind " + std::to_string(t.kind) + " are not supported yet");
    }
}

nb::object Types::decode_from(const detail::type_ref &t, const std::byte *data, std::uint32_t container,
                              std::uint32_t member, const Where &where) const {
    nb::object value = decode_stored(t, data, container, member, where);
    if (const Conversion *c = conversion(t))
        return through(c->read_as, std::move(value));
    return value;
}

nb::object Types::decode_stored(const detail::type_ref &t, const std::byte *data, std::uint32_t container,
                                std::uint32_t member, const Where &where) const {
    if (t.kind <= kind_bytes) {
        std::size_t size = t.size;
        if (detail::prefixed(t.kind)) {
            const auto length = load<std::uint32_t>(data);
            if (length > t.capacity)
                corrupt(where.name);
            data += 4;
            size = length;
        } else if (t.kind == kind_bool && load<std::uint8_t>(data) > 1) {
            corrupt(where.name);
        }
        if (t.kind == kind_bytes && read_as_bytearray(container, member))
            return nb::steal(PyByteArray_FromStringAndSize(reinterpret_cast<const char *>(data),
                                                           static_cast<Py_ssize_t>(size)));
        PyObject *value = sharedbox::decode(desc_of(t), reinterpret_cast<const char *>(data), size);
        if (value == nullptr)
            throw nb::python_error();
        return nb::steal(value);
    }
    if (is_scalar(t.kind)) {
        PyObject *value = scalars::decode(t.kind, {data, t.size}, where.name);
        if (value == nullptr)
            throw nb::python_error();
        return nb::steal(value);
    }
    if (t.kind == kind_decimal) {
        const auto length = load<std::uint32_t>(data);
        if (length > t.capacity)
            corrupt(where.name);
        PyObject *value = scalars::decode(kind_decimal, {data + 4, length}, where.name);
        if (value == nullptr)
            throw nb::python_error();
        return nb::steal(value);
    }
    const NodeInfo &n = nodes_[t.node];
    const detail::type_node &node = tree_.node(t.node);
    // A member of a collection or record as a new reference; a bool, int, float or str skips decode_from.
    auto element = [&](const detail::type_ref &m, const std::byte *at, std::uint32_t index) -> PyObject * {
        if (where.given != nullptr && (t.kind == kind_record || t.kind == kind_tuple)) {
            const auto found = where.given->find(bytearray_key(t.node, index));
            if (found != where.given->end())
                return out_view(m, found->second, at, where.name).release().ptr();
        }
        if (m.kind > kind_str || !conversions_.empty())
            return decode_from(m, at, t.node, index, where).release().ptr();
        PyObject *value = decode_plain(m, at, where.name);
        if (value == nullptr)
            throw nb::python_error();
        return value;
    };
    switch (t.kind) {
    case kind_enum:
    case kind_literal: {
        const auto position = load<std::uint16_t>(data);
        if (position >= node.count)
            corrupt(where.name);
        return nb::borrow(n.items[position]);
    }
    case kind_flag: {
        const nb::object bits = nb::steal(PyLong_FromUnsignedLongLong(load<std::uint64_t>(data)));
        PyObject *made = PyObject_CallFunctionObjArgs(n.cls, bits.ptr(), nullptr);
        if (made == nullptr) {
            // A Flag with the STRICT boundary raises ValueError for bits it does not declare.
            if (!PyErr_ExceptionMatches(PyExc_ValueError))
                throw nb::python_error();
            PyErr_Clear();
            corrupt(where.name);
        }
        return nb::steal(made);
    }
    case kind_optional: {
        const auto present = load<std::uint8_t>(data);
        if (present > 1)
            corrupt(where.name);
        if (present == 0)
            return nb::none();
        const detail::type_member &inner = tree_.member(node.members);
        return decode_from(inner.type, data + inner.offset, t.node, 0, where);
    }
    case kind_union: {
        const auto tag = load<std::uint8_t>(data);
        if (tag >= node.count)
            corrupt(where.name);
        const detail::type_member &m = tree_.member(node.members + tag);
        return decode_from(m.type, data + m.offset, t.node, tag, where);
    }
    case kind_list:
    case kind_set:
    case kind_dict: {
        const auto length = load<std::uint32_t>(data);
        if (length > node.capacity)
            corrupt(where.name);
        const detail::type_member &first = tree_.member(node.members);
        if (n.stored) {
            const std::span<const std::byte> stored(data, node.slots + std::size_t{length} * node.stride);
            if (t.kind == kind_list)
                return SlotStore::make<NativeCollection>(n.cls, nb::borrow(self_), t, where.name, stored);
            if (t.kind == kind_set)
                return SlotStore::make<NativeSet>(n.cls, nb::borrow(self_), t, where.name, stored);
            return SlotStore::make<NativeDict>(n.cls, nb::borrow(self_), t, where.name, stored);
        }
        if (t.kind == kind_dict) {
            const detail::type_member &value_member = tree_.member(node.members + 1);
            nb::dict out;
            for (std::uint32_t i = 0; i < length; ++i) {
                const std::byte *slot = data + node.slots + std::size_t{i} * node.stride;
                nb::object key = nb::steal(element(first.type, slot, 0));
                nb::object value = nb::steal(element(value_member.type, slot + value_member.offset, 1));
                if (PyDict_SetItem(out.ptr(), key.ptr(), value.ptr()) != 0)
                    throw nb::python_error();
            }
            return out;
        }
        auto slot = [&](std::uint32_t i) { return data + node.slots + std::size_t{i} * node.stride; };
        const bool is_list = n.cls == reinterpret_cast<PyObject *>(&PyList_Type);
        if (is_list || n.cls == reinterpret_cast<PyObject *>(&PyTuple_Type)) {
            nb::object out = nb::steal(is_list ? PyList_New(length) : PyTuple_New(length));
            if (!out.is_valid())
                throw nb::python_error();
            for (std::uint32_t i = 0; i < length; ++i)
                store_new_item(out.ptr(), is_list, i, element(first.type, slot(i), 0));
            return out;
        }
        // PySet_Add may fill a frozenset that no other code has seen yet.
        const bool frozen = n.cls == reinterpret_cast<PyObject *>(&PyFrozenSet_Type);
        nb::object out = nb::steal(frozen ? PyFrozenSet_New(nullptr) : PySet_New(nullptr));
        if (!out.is_valid())
            throw nb::python_error();
        for (std::uint32_t i = 0; i < length; ++i) {
            nb::object item = nb::steal(element(first.type, slot(i), 0));
            if (PySet_Add(out.ptr(), item.ptr()) != 0)
                throw nb::python_error();
        }
        return out;
    }
    case kind_record:
    case kind_tuple: {
        auto member = [&](std::uint32_t i) -> const detail::type_member & {
            return tree_.member(node.members + i);
        };
        if (n.form == 3) {
            nb::dict out;
            for (std::uint32_t i = 0; i < node.count; ++i) {
                const detail::type_member &m = member(i);
                if (n.required[i]) {
                    nb::object value = nb::steal(element(m.type, data + m.offset, i));
                    if (PyDict_SetItem(out.ptr(), n.attrs[i], value.ptr()) != 0)
                        throw nb::python_error();
                    continue;
                }
                const auto present = load<std::uint8_t>(data + m.offset);
                if (present > 1)
                    corrupt(where.name);
                if (present == 1) {
                    const detail::type_member &inner = tree_.member(tree_.node(m.type.node).members);
                    nb::object value =
                        decode_from(inner.type, data + m.offset + inner.offset, m.type.node, 0, where);
                    if (PyDict_SetItem(out.ptr(), n.attrs[i], value.ptr()) != 0)
                        throw nb::python_error();
                }
            }
            return out;
        }
        Scratch<PyObject *, 16> members(node.count);
        const Release release{members.span()};
        for (std::uint32_t i = 0; i < node.count; ++i)
            members[i] = element(member(i).type, data + member(i).offset, i);
        return make_record(n, members.span());
    }
    case kind_timed: {
        const detail::type_member &inner = tree_.member(node.members);
        PyObject *args[2] = {nullptr, nullptr};
        struct Release {
            PyObject **held;
            ~Release() {
                Py_XDECREF(held[0]);
                Py_XDECREF(held[1]);
            }
        } release{args};
        args[0] = element(inner.type, data + inner.offset, 0);
        args[1] = PyLong_FromLongLong(load<long long>(data + timestamp_at(inner.type)));
        if (args[1] == nullptr)
            throw nb::python_error();
        PyObject *made = PyObject_Vectorcall(n.cls, args, 2, nullptr);
        return nb::steal(owned(made));
    }
    case kind_array:
        return decode_array(t, data, nullptr);
    case kind_max_array:
        return decode_max_array(t, data, nullptr, where.name);
    default:
        raise(PyExc_TypeError,
              where.name + ": values of kind " + std::to_string(t.kind) + " are not supported yet");
    }
}

nb::object Types::decode_member(const detail::type_ref &collection, std::uint32_t member, const std::byte *slot,
                                const std::string &label) const {
    const detail::type_member &m = tree_.member(tree_.node(collection.node).members + member);
    // The offset of a list's or set's member is that of the first slot, and a dict's key starts its slot.
    const std::byte *at = member == 0 ? slot : slot + m.offset;
    if (m.type.kind <= kind_str && conversions_.empty())
        return nb::steal(owned(decode_plain(m.type, at, label)));
    return decode_from(m.type, at, collection.node, member, {label});
}

void Types::encode_member(const detail::type_ref &collection, std::uint32_t member, PyObject *value,
                          std::byte *slot, const std::string &label) const {
    const detail::type_member &m = tree_.member(tree_.node(collection.node).members + member);
    encode_into(m.type, value, member == 0 ? slot : slot + m.offset, {label});
}

nb::ndarray<nb::ro> Types::array_view(const detail::type_ref &t, PyObject *value, const Where &where) const {
    const NodeInfo &n = nodes_[t.node];
    const detail::type_node &node = tree_.node(t.node);
    nb::ndarray<nb::ro> view;
    const bool imported = nb::try_cast(nb::handle(value), view, false);
    if (imported && view.device_type() != nb::device::cpu::value)
        wrong(where.name, "an array in CPU memory", value);
    if (!imported || view.dtype() != nb::dlpack::dtype{node.dtype.code, node.dtype.bits, node.dtype.lanes}) {
        // numpy exports no DLPack type for bfloat16, so an ml_dtypes bfloat16 array is taken as its uint16 view.
        if (!n.as_uint16 || !numpy_bfloat16(value))
            wrong(where.name,
                  imported ? "an array of the field's DType" : "an array with __dlpack__ or the buffer protocol",
                  value);
        const nb::object bits = nb::steal(PyObject_CallMethod(value, "view", "s", "uint16"));
        if (!bits.is_valid())
            throw nb::python_error();
        if (!nb::try_cast(bits, view, false) || view.device_type() != nb::device::cpu::value ||
            view.dtype() != nb::dlpack::dtype{1, 16, 1})
            wrong(where.name, "an array of the field's DType", value);
    }
    const bool at_most = t.kind == kind_max_array;
    bool same = view.ndim() == node.ndim;
    for (std::size_t i = 0; same && i < node.ndim; ++i) {
        const std::uint64_t dim = tree_.number(node.numbers + static_cast<std::uint32_t>(i));
        same = at_most ? view.shape(i) <= dim : view.shape(i) == dim;
    }
    if (!same && at_most)
        refuse_max_shape(
            where.name, node.ndim,
            [&](std::size_t i) { return tree_.number(node.numbers + static_cast<std::uint32_t>(i)); }, view.ndim(),
            [&](std::size_t i) { return view.shape(i); });
    if (!same)
        raise(PyExc_ValueError, where.name + " holds an array of the field's Shape; the value's shape differs");
    return view;
}

nb::ndarray<nb::c_contig, nb::device::cpu> Types::array_out_of(const detail::type_ref &t, const std::string &name,
                                                               PyObject *out) const {
    const NodeInfo &n = nodes_[t.node];
    const detail::type_node &node = tree_.node(t.node);
    nb::dlpack::dtype want{node.dtype.code, node.dtype.bits, node.dtype.lanes};
    nb::ndarray<nb::c_contig, nb::device::cpu> view;
    if (!nb::try_cast(nb::handle(out), view, false)) {
        // numpy exports no DLPack type for bfloat16, so an ml_dtypes bfloat16 array is filled through its uint16
        // view.
        nb::object bits;
        if (n.as_uint16 && numpy_bfloat16(out)) {
            bits = nb::steal(PyObject_CallMethod(out, "view", "s", "uint16"));
            if (!bits.is_valid())
                throw nb::python_error();
            want = {1, 16, 1};
        }
        if (!bits.is_valid() || !nb::try_cast(bits, view, false))
            refuse_out(name, bits.is_valid() ? bits : nb::handle(out));
    }
    if (view.dtype() != want)
        raise(PyExc_ValueError,
              name + ": out has dtype " + dtype_text(view.dtype()) + ", the field holds " + dtype_text(want));
    bool same = view.ndim() == node.ndim;
    for (std::size_t i = 0; same && i < node.ndim; ++i)
        same = view.shape(i) == tree_.number(node.numbers + static_cast<std::uint32_t>(i));
    if (!same)
        raise(PyExc_ValueError, name + ": out has shape " +
                                    shape_text(view.ndim(), [&](std::size_t i) { return view.shape(i); }) +
                                    ", the field holds " + shape_text(node.ndim, [&](std::size_t i) {
                                        return tree_.number(node.numbers + static_cast<std::uint32_t>(i));
                                    }));
    return view;
}

nb::ndarray<nb::c_contig, nb::device::cpu> Types::array_out(std::uint32_t index, PyObject *out) const {
    const detail::type_ref &t = field(index);
    const std::string &name = labels_[index];
    if (t.kind != kind_array && t.kind != kind_max_array)
        raise(PyExc_TypeError, name + " is not an array field");
    return array_out_of(t, name, out);
}

bool Types::field_is_max_array(std::uint32_t index) const { return field(index).kind == kind_max_array; }

nb::tuple Types::max_array_shape(std::uint32_t index, const std::byte *line, std::uint64_t used) const {
    const detail::type_ref &t = field(index);
    if (stored_bytes(t, line) != used)
        corrupt(labels_[index]);
    const detail::type_node &node = tree_.node(t.node);
    nb::object shape = nb::steal(owned(PyTuple_New(node.ndim)));
    for (std::uint32_t i = 0; i < node.ndim; ++i)
        store_new_item(shape.ptr(), false, i,
                       owned(PyLong_FromUnsignedLongLong(load<std::uint64_t>(line + std::size_t{i} * 8))));
    return nb::borrow<nb::tuple>(shape);
}

Types::ArrayTarget Types::array_target(std::uint32_t index, std::span<const std::uint32_t> path,
                                       PyObject *out) const {
    const detail::type_ref *at = &field(index);
    std::string name = labels_[index];
    std::uint64_t offset = 0;
    std::uint64_t key = field_container;
    for (const std::uint32_t step : path) {
        const detail::type_ref &t = *at;
        if (t.kind != kind_record && t.kind != kind_tuple)
            raise(PyExc_TypeError,
                  name + " has no array at that place; arrays are reached through records and tuples only");
        const detail::type_node &node = tree_.node(t.node);
        if (step >= node.count)
            raise(PyExc_TypeError, name + " has no member " + std::to_string(step));
        const detail::type_member &m = tree_.member(node.members + step);
        key = bytearray_key(t.node, step);
        offset += m.offset;
        const NodeInfo &n = nodes_[t.node];
        if (t.kind == kind_record && n.form <= 1)
            name += std::string(".") + nb::borrow<nb::str>(n.attrs[step]).c_str();
        else
            name += "[" + std::to_string(step) + "]";
        at = &m.type;
    }
    if (at->kind != kind_array && at->kind != kind_max_array)
        raise(PyExc_TypeError, name + " is not an array");
    // A max_array's out has its maximum shape, the shape array_out_of checks.
    return {array_out_of(*at, name, out), offset, at->size, key, at->kind == kind_max_array ? at : nullptr};
}

std::vector<Types::ArrayTarget> Types::item_targets(std::uint32_t index, std::vector<ArrayTarget> given) const {
    std::vector<ArrayTarget> targets = std::move(given);
    const std::size_t passed = targets.size();
    auto walk = [&](auto &self, const detail::type_ref &t, std::uint64_t offset) -> void {
        if (t.kind == kind_max_array) {
            for (std::size_t i = 0; i < passed; ++i)
                if (targets[i].offset == offset)
                    return;
            targets.push_back({{}, offset, t.size, 0, &t});
            return;
        }
        if (t.kind != kind_record && t.kind != kind_tuple)
            return;
        const detail::type_node &node = tree_.node(t.node);
        for (std::uint32_t i = 0; i < node.count; ++i) {
            const detail::type_member &m = tree_.member(node.members + i);
            self(self, m.type, offset + m.offset);
        }
    };
    walk(walk, field(index), 0);
    std::sort(targets.begin(), targets.end(),
              [](const ArrayTarget &a, const ArrayTarget &b) { return a.offset < b.offset; });
    return targets;
}

std::vector<Types::ArrayTarget> Types::fresh_targets(std::uint32_t index,
                                                     std::unordered_map<std::uint64_t, PyObject *> &given,
                                                     std::vector<nb::object> &keep) const {
    std::vector<ArrayTarget> targets;
    auto walk = [&](auto &self, const detail::type_ref &t, std::uint64_t offset) -> void {
        if (t.kind != kind_record && t.kind != kind_tuple)
            return;
        const detail::type_node &node = tree_.node(t.node);
        for (std::uint32_t i = 0; i < node.count; ++i) {
            const detail::type_member &m = tree_.member(node.members + i);
            if (m.type.kind != kind_array) {
                self(self, m.type, offset + m.offset);
                continue;
            }
            std::unique_ptr<std::byte[]> buffer(new std::byte[m.type.size == 0 ? 1 : m.type.size]);
            std::byte *raw = buffer.get();
            nb::capsule owner(raw, [](void *p) noexcept { delete[] static_cast<std::byte *>(p); });
            // Released only once the capsule exists, so a failure to make it does not leak the buffer.
            buffer.release();
            const std::size_t bytes = m.type.size;
            const std::uint64_t key = bytearray_key(t.node, i);
            targets.push_back({nb::ndarray<nb::c_contig, nb::device::cpu>(raw, 1, &bytes, owner, nullptr,
                                                                          nb::dtype<std::uint8_t>()),
                               offset + m.offset, m.type.size, key, nullptr});
            keep.push_back(wrap_array(m.type, raw, owner));
            given.emplace(key, keep.back().ptr());
        }
    };
    walk(walk, field(index), 0);
    return targets;
}

nb::object Types::out_view(const detail::type_ref &t, PyObject *out, const std::byte *data,
                           const std::string &name) const {
    if (t.kind != kind_max_array)
        return nb::borrow(out);
    // The shape is checked and used from one copy of the line: data may be a live mapping, where a
    // writer could change the line between a check and a second read.
    std::byte line[64];
    std::memcpy(line, data, sizeof line);
    if (stored_bytes(t, line) == UINT64_MAX)
        corrupt(name);
    const detail::type_node &node = tree_.node(t.node);
    std::size_t shape[8];
    for (std::uint32_t i = 0; i < node.ndim; ++i)
        shape[i] = static_cast<std::size_t>(load<std::uint64_t>(line + std::size_t{i} * 8));
    auto *raw = static_cast<std::byte *>(array_out_of(t, name, out).data());
    return wrap_array(t, raw, out, {shape, node.ndim});
}

nb::object Types::decode_given(std::uint32_t index, std::span<const std::byte> bytes,
                               const std::unordered_map<std::uint64_t, PyObject *> &given) const {
    const detail::type_ref &t = field(index);
    const std::string &name = labels_[index];
    if (bytes.size() != t.size)
        raise(PyExc_ValueError, name + ": the stored value has the wrong size");
    return decode_from(t, bytes.data(), field_container, index, {name, &given});
}

void Types::copy_array(const nb::ndarray<nb::ro> &view, std::byte *out) {
    if (view.nbytes() >= detail::large_copy) {
        nb::gil_scoped_release unlocked;
        gather(view, out);
    } else {
        gather(view, out);
    }
}

nb::object Types::decode_array(const detail::type_ref &t, const std::byte *data,
                               std::unique_ptr<std::byte[]> *owned) const {
    std::unique_ptr<std::byte[]> buffer;
    if (owned != nullptr && owned->get() == data) {
        buffer = std::move(*owned);
    } else {
        buffer.reset(new std::byte[t.size]);
        if (t.size >= detail::large_copy) {
            nb::gil_scoped_release unlocked;
            std::memcpy(buffer.get(), data, t.size);
        } else {
            std::memcpy(buffer.get(), data, t.size);
        }
    }
    std::byte *raw = buffer.get();
    nb::capsule owner(raw, [](void *p) noexcept { delete[] static_cast<std::byte *>(p); });
    // Released only once the capsule exists, so a failure to make it does not leak the buffer.
    buffer.release();
    return wrap_array(t, raw, owner);
}

nb::object Types::decode_max_array(const detail::type_ref &t, const std::byte *data,
                                   std::unique_ptr<std::byte[]> *owned, const std::string &name) const {
    // One copy of the shape line for the check and for the shape, as in out_view.
    std::byte line[64];
    std::memcpy(line, data, sizeof line);
    const std::uint64_t bytes = detail::max_array_bytes(tree_, t, line);
    if (bytes == UINT64_MAX)
        corrupt(name);
    const detail::type_node &node = tree_.node(t.node);
    std::size_t shape[8];
    for (std::uint32_t i = 0; i < node.ndim; ++i)
        shape[i] = static_cast<std::size_t>(load<std::uint64_t>(line + std::size_t{i} * 8));
    std::unique_ptr<std::byte[]> buffer;
    std::byte *raw = nullptr;
    // A buffer mostly beyond the stored elements is not kept: its unused room would live as long as the array.
    if (owned != nullptr && owned->get() == data && bytes >= t.size / 2) {
        buffer = std::move(*owned);
        raw = buffer.get() + 64;
    } else {
        buffer.reset(new std::byte[bytes == 0 ? 1 : bytes]);
        raw = buffer.get();
        if (bytes >= detail::large_copy) {
            nb::gil_scoped_release unlocked;
            std::memcpy(raw, data + 64, bytes);
        } else {
            std::memcpy(raw, data + 64, bytes);
        }
    }
    nb::capsule owner(buffer.get(), [](void *p) noexcept { delete[] static_cast<std::byte *>(p); });
    // Released only once the capsule exists, so a failure to make it does not leak the buffer.
    buffer.release();
    return wrap_array(t, raw, owner, {shape, node.ndim});
}

nb::object Types::wrap_array(const detail::type_ref &t, std::byte *raw, nb::handle owner,
                             std::span<const std::size_t> given) const {
    const NodeInfo &n = nodes_[t.node];
    const detail::type_node &node = tree_.node(t.node);
    std::size_t shape[8];
    for (std::uint32_t i = 0; i < node.ndim; ++i)
        shape[i] = given.empty() ? static_cast<std::size_t>(tree_.number(node.numbers + i)) : given[i];
    const nb::dlpack::dtype dtype = n.as_uint16
                                        ? nb::dlpack::dtype{1, 16, 1}
                                        : nb::dlpack::dtype{node.dtype.code, node.dtype.bits, node.dtype.lanes};
    // array_api makes a nanobind.nb_ndarray with __dlpack__; a framework-less ndarray casts to a bare capsule.
    nb::object array = nb::cast(nb::ndarray<nb::array_api>(raw, node.ndim, shape, owner, nullptr, dtype));
    if (n.cls == Py_None)
        return array;
    PyObject *made = PyObject_CallFunctionObjArgs(n.cls, array.ptr(), nullptr);
    return nb::steal(owned(made));
}

nb::object Types::array_over(std::uint32_t index, std::byte *data, nb::handle owner,
                             std::span<const std::size_t> shape) const {
    const detail::type_ref &t = field(index);
    if (t.kind == kind_array)
        return wrap_array(t, data, owner);
    if (t.kind != kind_max_array)
        raise(PyExc_TypeError, labels_[index] + " is not an array field");
    const detail::type_node &node = tree_.node(t.node);
    std::size_t stored[8];
    if (shape.empty()) {
        // One copy of the shape line for the check and for the shape, as in out_view.
        std::byte seen[64];
        std::memcpy(seen, data, sizeof seen);
        if (detail::max_array_bytes(tree_, t, seen) == UINT64_MAX)
            corrupt(labels_[index]);
        for (std::uint32_t i = 0; i < node.ndim; ++i)
            stored[i] = static_cast<std::size_t>(load<std::uint64_t>(seen + std::size_t{i} * 8));
        shape = {stored, node.ndim};
    } else {
        std::uint64_t line[8] = {};
        for (std::size_t i = 0; i < shape.size(); ++i)
            line[i] = shape[i];
        std::memcpy(data, line, sizeof line);
    }
    return wrap_array(t, data + 64, owner, shape);
}

void Types::check_max_shape(std::uint32_t index, std::span<const std::int64_t> shape) const {
    const detail::type_ref &t = field(index);
    const detail::type_node &node = tree_.node(t.node);
    auto maximum = [&](std::size_t i) { return tree_.number(node.numbers + static_cast<std::uint32_t>(i)); };
    bool fits = shape.size() == node.ndim;
    for (std::size_t i = 0; fits && i < shape.size(); ++i)
        fits = shape[i] >= 0 && static_cast<std::uint64_t>(shape[i]) <= maximum(i);
    if (!fits)
        refuse_max_shape(labels_[index], node.ndim, maximum, shape.size(),
                         [&](std::size_t i) { return shape[i]; });
}

bool Types::holds_array(const detail::type_ref &t) const {
    if (t.kind == kind_array || t.kind == kind_max_array)
        return true;
    if (t.kind != kind_record && t.kind != kind_tuple)
        return false;
    const detail::type_node &node = tree_.node(t.node);
    for (std::uint32_t i = 0; i < node.count; ++i)
        if (holds_array(tree_.member(node.members + i).type))
            return true;
    return false;
}

nb::object Types::with_arrays(std::uint32_t index, PyObject *template_item, std::byte *data,
                              nb::handle owner) const {
    const detail::type_ref &t = field(index);
    if (template_item == Py_None) {
        if (t.kind != kind_array && t.kind != kind_max_array)
            raise(PyExc_TypeError, labels_[index] + " is not an array, so writing needs a template item");
    } else if (t.kind == kind_array) {
        // The template's array is replaced, never read, so any shape and dtype will do.
        nb::ndarray<nb::ro> view;
        if (!nb::try_cast(nb::handle(template_item), view, false) && !numpy_bfloat16(template_item))
            wrong(labels_[index], "an array with __dlpack__ or the buffer protocol", template_item);
    } else if (!holds_array(t)) {
        // A template that leads to no array is the item itself, so it is checked as sending it would be.
        std::unique_ptr<std::byte[]> scratch(new std::byte[t.size]);
        encode_into(t, template_item, scratch.get(), {labels_[index]});
    }
    return rebuild(t, template_item, data, owner, {labels_[index]});
}

nb::object Types::rebuild(const detail::type_ref &t, PyObject *value, std::byte *data, nb::handle owner,
                          const Where &where) const {
    if (t.kind == kind_array)
        return wrap_array(t, data, owner);
    if (t.kind == kind_max_array) {
        // Without a template array the view has the maximum shape; the shape line is written by send.
        if (value == nullptr || value == Py_None)
            return wrap_array(t, data + 64, owner);
        const nb::ndarray<nb::ro> view = array_view(t, value, where);
        std::size_t shape[8];
        for (std::size_t i = 0; i < view.ndim(); ++i)
            shape[i] = view.shape(i);
        return wrap_array(t, data + 64, owner, {shape, view.ndim()});
    }
    if (!holds_array(t))
        return nb::borrow(value);
    const NodeInfo &n = nodes_[t.node];
    const detail::type_node &node = tree_.node(t.node);
    auto member = [&](std::uint32_t i) -> const detail::type_member & { return tree_.member(node.members + i); };
    if (n.form == 3) {
        if (!scalars::is_mapping(value))
            wrong(where.name, "a mapping with the TypedDict's keys", value);
        nb::dict out;
        if (PyDict_Update(out.ptr(), value) != 0)
            throw nb::python_error();
        for (std::uint32_t i = 0; i < node.count; ++i) {
            const detail::type_member &m = member(i);
            if (!holds_array(m.type))
                continue;
            PyObject *v = PyDict_GetItemWithError(out.ptr(), n.attrs[i]);
            if (v == nullptr && PyErr_Occurred())
                throw nb::python_error();
            // An array member's value is replaced, never read, so only a record or tuple member must be there.
            if (v == nullptr && m.type.kind != kind_array && m.type.kind != kind_max_array)
                raise(PyExc_TypeError,
                      where.name + " needs key '" + std::string(nb::borrow<nb::str>(n.attrs[i]).c_str()) + "'");
            out[nb::handle(n.attrs[i])] = rebuild(m.type, v, data + m.offset, owner, where);
        }
        return out;
    }
    if (n.form == 2 ? !PyTuple_Check(value) : !instance(value, n.cls))
        wrong(where.name, n.form == 2 ? std::string("a tuple") : "a " + type_name(n.cls), value);
    if (n.form != 0 && PyTuple_Size(value) != node.count)
        raise(PyExc_ValueError, where.name + " holds a tuple of " + std::to_string(node.count) +
                                    " items; the value has " + std::to_string(PyTuple_Size(value)));
    Scratch<PyObject *, 16> members(node.count);
    const Release release{members.span()};
    for (std::uint32_t i = 0; i < node.count; ++i) {
        nb::object v = n.form == 0 ? nb::steal(PyObject_GetAttr(value, n.attrs[i]))
                                   : nb::borrow(PyTuple_GetItem(value, static_cast<Py_ssize_t>(i)));
        if (!v.is_valid())
            throw nb::python_error();
        const detail::type_member &m = member(i);
        if (holds_array(m.type))
            v = rebuild(m.type, v.ptr(), data + m.offset, owner, where);
        members[i] = v.release().ptr();
    }
    return make_record(n, members.span());
}

bool Types::accepts(const detail::type_ref &t, PyObject *value) const {
    switch (t.kind) {
    case kind_bool:
        return PyBool_Check(value) || scalars::is_numpy_bool(value);
    case kind_int:
        return scalars::is_integer(value);
    case kind_float:
        return scalars::is_real(value);
    case kind_str:
        return PyUnicode_Check(value);
    case kind_bytes:
        return PyBytes_Check(value) || PyByteArray_Check(value) || PyMemoryView_Check(value);
    default:
        break;
    }
    if (t.kind >= kind_complex && t.kind <= kind_datetime64)
        return scalars::accepts(t.kind, value);
    const NodeInfo &n = nodes_[t.node];
    switch (t.kind) {
    case kind_enum:
        return reinterpret_cast<PyObject *>(Py_TYPE(value)) == n.cls;
    case kind_flag:
        return instance(value, n.cls);
    case kind_literal:
        return literal_position(n, value) >= 0;
    case kind_optional:
        return value == Py_None || accepts(tree_.member(tree_.node(t.node).members).type, value);
    case kind_union: {
        const detail::type_node &node = tree_.node(t.node);
        for (std::uint32_t i = 0; i < node.count; ++i)
            if (accepts(tree_.member(node.members + i).type, value))
                return true;
        return false;
    }
    case kind_list:
        return scalars::is_sequence(value) && !PyUnicode_Check(value) && !PyBytes_Check(value) &&
               !PyByteArray_Check(value);
    case kind_set:
        return scalars::is_set(value);
    case kind_dict:
        return scalars::is_mapping(value);
    case kind_record:
    case kind_tuple:
        if (n.form == 3)
            return scalars::is_mapping(value);
        return n.form == 2 ? PyTuple_Check(value) != 0 : instance(value, n.cls);
    case kind_timed:
        return instance(value, n.cls);
    default:
        return false;
    }
}

} // namespace sharedbox
