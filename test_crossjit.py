import gc
import sys

import pytest
from pyroaring import BitMap, BitMap64, FrozenBitMap

from bench_crossjit import OPERATIONS, inputs


def three_nodes(a, b, c):
    return (a | b) & c | a


def shared(a, b, c):
    return (a | b) & (a | c)


def escaped(a, b, c):
    intermediate = a | b
    return intermediate, intermediate & c


@pytest.mark.parametrize('function', (*OPERATIONS, three_nodes, shared))
@pytest.mark.parametrize('name', ('empty', 'singleton', 'small_sparse_high',
                                 'medium_dense_high', 'large_sparse_low'))
def test_results(function, name):
    if name == 'empty':
        data = (BitMap(), BitMap(), BitMap())
    elif name == 'singleton':
        data = (BitMap([1]), BitMap([2]), BitMap([1]))
    else:
        data = inputs(name)
    before = tuple(bitmap.serialize() for bitmap in data)
    expected = function(*(set(bitmap) for bitmap in data))
    for _ in range(12000 if name == 'small_sparse_high' else 100):
        result = function(*data)
    assert type(result) is BitMap
    assert set(result) == expected
    assert not result.copy_on_write
    assert before == tuple(bitmap.serialize() for bitmap in data)
    assert set(function(data[0], data[0], data[2])) == function(set(data[0]), set(data[0]), set(data[2]))


def test_guard_miss_and_lifetime():
    function = OPERATIONS[3]
    data = inputs('small_sparse_high')
    for _ in range(12000):
        function(*data)
    references = tuple(sys.getrefcount(bitmap) for bitmap in data)
    for _ in range(20000):
        result = function(*data)
    assert references == tuple(sys.getrefcount(bitmap) for bitmap in data)
    data[0].add(99999)
    data[2].add(99999)
    assert 99999 in function(*data)
    data[0].remove(99999)
    assert 99999 not in function(*data)
    cow = tuple(BitMap(bitmap, copy_on_write=True) for bitmap in (list(value) for value in data))
    before = tuple(bitmap.serialize() for bitmap in cow)
    assert set(function(*cow)) == function(*(set(bitmap) for bitmap in cow))
    assert before == tuple(bitmap.serialize() for bitmap in cow)
    with pytest.raises(ValueError):
        function(data[0], cow[1], data[2])
    result.add(88888)
    assert all(88888 not in bitmap for bitmap in data)
    del result
    gc.collect()


@pytest.mark.parametrize('kind', (FrozenBitMap, BitMap64))
def test_unsupported_type(kind):
    data = tuple(kind(range(i, i + 8)) for i in range(3))
    for function in OPERATIONS:
        result = function(*data)
        assert type(result) is kind
        assert set(result) == function(*(set(bitmap) for bitmap in data))


def test_subclass_and_escape():
    calls = []
    class Child(BitMap):
        def _check_compatibility(self, other):
            calls.append(other)
            super()._check_compatibility(other)
    a = Child([1, 2])
    b, c = BitMap([2, 3]), BitMap([3, 4])
    assert set((a | b) & c) == {3}
    assert calls == [b, c]
    for _ in range(12000):
        intermediate, result = escaped(b, c, b)
    assert set(intermediate) == {2, 3, 4}
    assert set(result) == {2, 3}
    intermediate.add(42)
    assert 42 not in result and 42 not in b and 42 not in c
    with pytest.raises(TypeError):
        OPERATIONS[2](b, None, c)
