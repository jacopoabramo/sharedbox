`sharedbox::set_add`, `sharedbox::set_contains`, `sharedbox::set_erase`,
`sharedbox::dict_put`, `sharedbox::dict_find` and `sharedbox::dict_erase`
change or search a set or dict field in a copy of a record or item, and
`sbx_set_add`, `sbx_set_contains`, `sbx_set_erase`, `sbx_dict_put`,
`sbx_dict_find` and `sbx_dict_erase` do the same for a top-level field from C.
The generated header declares `add_<path>`, `contains_<path>` and
`erase_<path>` for each `BoundedSet` and `put_<path>`, `find_<path>` and
`erase_<path>` for each `BoundedDict`, to call inside `update`. Each stores an
element or key in the form Python stores it, with zero padding, `-0.0` as `0.0`
and the fold bit of a naive time cleared, and keeps an equal one only once.
