import gc
import json
import os
import random
import statistics
import time

from pyroaring import BitMap


def union(a, b, c):
    return a | b


def intersection(a, b, c):
    return a & b


def union_union(a, b, c):
    return a | b | c


def union_intersection(a, b, c):
    return (a | b) & c


def intersection_union(a, b, c):
    return (a & b) | c


def intersection_intersection(a, b, c):
    return a & b & c


def xor(a, b, c):
    return a ^ b


def xor_intersection(a, b, c):
    return (a ^ b) & c


OPERATIONS = (union, intersection, union_union, union_intersection,
              intersection_union, intersection_intersection, xor, xor_intersection)


def inputs(name):
    if name == 'small_sparse_high':
        return tuple(BitMap(range(i * 48, i * 48 + 192, 3), optimize=False)
                     for i in range(3))
    if name == 'medium_dense_high':
        return tuple(BitMap(range(i * 2048, i * 2048 + 8192), optimize=False)
                     for i in range(3))
    rng = random.Random(1729)
    return tuple(BitMap(rng.sample(range(1 << 22), 20000), optimize=False)
                 for _ in range(3))


def measure(function, data):
    expected = function(*data)
    for _ in range(300):
        result = function(*data)
    assert result == expected
    iterations = 256
    while True:
        start = time.perf_counter_ns()
        for _ in range(iterations):
            result = function(*data)
        if time.perf_counter_ns() - start >= 40000000:
            break
        iterations *= 2
    samples = []
    for _ in range(7):
        start = time.perf_counter_ns()
        for _ in range(iterations):
            result = function(*data)
        samples.append((time.perf_counter_ns() - start) / iterations)
    assert result == expected
    return {'ns': statistics.median(samples), 'samples_ns': samples,
            'iterations': iterations}


if __name__ == '__main__':
    os.sched_setaffinity(0, {0})
    gc.disable()
    rows = []
    for name in ('small_sparse_high', 'medium_dense_high', 'large_sparse_low'):
        data = inputs(name)
        before = tuple(bitmap.serialize() for bitmap in data)
        for function in OPERATIONS:
            rows.append({'workload': function.__name__, 'input': name,
                         **measure(function, data)})
        assert before == tuple(bitmap.serialize() for bitmap in data)
    print(json.dumps(rows))
