from cpython.ref cimport PyObject, Py_INCREF
from cpython.object cimport PyTypeObject

cdef extern from "crossjit_adapter.h":
    int crossjit_register(PyTypeObject *, croaring.roaring_bitmap_t *(*)(PyObject *) noexcept,
                          PyObject *(*)(croaring.roaring_bitmap_t *) except NULL) except -1

cdef croaring.roaring_bitmap_t *crossjit_get_bitmap(PyObject *value) noexcept:
    return (<AbstractBitMap><object>value)._c_bitmap

cdef tuple crossjit_new_args = (None, False, True, True)

cdef PyObject *crossjit_make_bitmap(croaring.roaring_bitmap_t *pointer) except NULL:
    cdef BitMap result = (<PyTypeObject *>BitMap).tp_new(BitMap, <PyObject *>crossjit_new_args, NULL)
    result._c_bitmap = pointer
    Py_INCREF(result)
    return <PyObject *>result

crossjit_register(<PyTypeObject *>BitMap, crossjit_get_bitmap, crossjit_make_bitmap)
