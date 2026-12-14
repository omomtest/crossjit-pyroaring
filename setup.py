#! /usr/bin/env python3

import os
import platform
import sysconfig
from pathlib import Path
from distutils.sysconfig import get_config_vars

from setuptools import setup
from setuptools.extension import Extension

PKG_DIR = 'pyroaring'

PLATFORM_WINDOWS = (platform.system() == 'Windows')
PLATFORM_MACOSX = (platform.system() == 'Darwin')

# Read version file from the src
with open("pyroaring/version.pxi") as fp:
    exec(fp.read())
    VERSION = __version__  # noqa: F821


# Remove -Wstrict-prototypes option
# See http://stackoverflow.com/a/29634231/4110059
if not PLATFORM_WINDOWS:
    cfg_vars = get_config_vars()
    for key, value in cfg_vars.items():
        if type(value) is str:
            cfg_vars[key] = value.replace("-Wstrict-prototypes", "")

try:
    with open('README.rst') as f:
        long_description = ''.join(f.readlines())
except (IOError, ImportError, RuntimeError):
    print('Could not generate long description.')
    long_description = ''


if PLATFORM_WINDOWS:
    # MSVC defaults to C++14, so no explicit C++ standard flag is needed.
    # roaring.c requires C11 for features like alignof and _Static_assert.
    ext_compile_args = []
    c_compile_args = ['/std:c11']
else:
    c_compile_args = ['-D__STDC_LIMIT_MACROS', '-D__STDC_CONSTANT_MACROS', '-D _GLIBCXX_ASSERTIONS']
    if PLATFORM_MACOSX:
        c_compile_args.append('-mmacosx-version-min=10.14')
    if 'DEBUG' in os.environ:
        c_compile_args.extend(['-O0', '-g'])
    else:
        c_compile_args.append('-O3')
    if 'ARCHI' in os.environ:
        if os.environ['ARCHI'] != "generic":
            c_compile_args.append('-march=%s' % os.environ['ARCHI'])
    # The '-march=native' flag is not universally allowed. In particular, it
    # will systematically fail on aarch64 systems (like the new Apple M1 systems). It
    # also creates troubles under macOS with pip installs and requires ugly workarounds.
    # The best way to handle people who want to use -march=native is to ask them
    # to pass ARCHI=native to their build process.
    # else:
    #    c_compile_args.append('-march=native')
    ext_compile_args = c_compile_args + ['-std=c++11']
    c_compile_args = c_compile_args + ['-std=c11']

crossjit_include = []
crossjit_header = Path(sysconfig.get_path('include')) / 'cpython' / 'jit.h'
if crossjit_header.exists() and 'PYJIT_PROVIDER_ABI_VERSION' in crossjit_header.read_text():
    from crossjit_generator.abi import (
        OperationSpec,
        ProviderAbiSpec,
        ProviderCallbacks,
        SemanticSummarySpec,
        generate_provider_abi_header,
    )
    from crossjit_generator.execution import (
        ExecutionLimits, Primitive, ScalarLoop, ScalarType, generate_execution_header,
    )
    crossjit_directory = Path('build/crossjit')
    crossjit_directory.mkdir(parents=True, exist_ok=True)
    crossjit_loops = (ScalarLoop('u32', ScalarType('unsigned', 32),
                                (Primitive('ADD', 0, 'left + right'),)),)
    (crossjit_directory / 'generated_crossjit_execution.h').write_text(
        generate_execution_header(ExecutionLimits(), crossjit_loops))
    bitmap_summary = SemanticSummarySpec(
        mutation='none',
        result_alias='fresh',
        materialization='virtualizable',
        replayability='replayable',
        may_raise=True,
        exact_result_type_expr='crossjit_type',
    )
    pyroaring_abi = ProviderAbiSpec(
        prefix='pyroaring_cj',
        provider_name='pyroaring',
        abi_version=8,
        operations=(
            OperationSpec('bit_or', 'binary', 'NB_OR', 'crossjit_type', 'crossjit_type',
                          semantic_id=1, summary=bitmap_summary),
            OperationSpec('bit_and', 'binary', 'NB_AND', 'crossjit_type', 'crossjit_type',
                          semantic_id=2, summary=bitmap_summary),
            OperationSpec('bit_xor', 'binary', 'NB_XOR', 'crossjit_type', 'crossjit_type',
                          semantic_id=3, summary=bitmap_summary),
        ),
        callbacks=ProviderCallbacks(
            prepare_region='crossjit_prepare',
            lower_guards='crossjit_lower_guards',
            lower_region='crossjit_lower_region',
            execute='crossjit_execute',
            destroy_contract='crossjit_destroy_contract',
            destroy_guard_plan='crossjit_destroy_guards',
            destroy_exec_plan='crossjit_destroy_execution',
        ),
    )
    (crossjit_directory / 'generated_pyroaring_abi.h').write_text(
        generate_provider_abi_header(pyroaring_abi))
    crossjit_include.append(str(crossjit_directory.resolve()))

pyroaring_module = Extension(
    'pyroaring',
    sources=[os.path.join(PKG_DIR, 'pyroaring.pyx')],
    extra_compile_args=ext_compile_args,
    language='c++',
    include_dirs=crossjit_include,
)

# roaring.c is compiled as a separate static library because it must be compiled
# as C (not C++), with a C11 standard flag.
libraries = [(
    'croaring',
    {
        'sources': [os.path.join(PKG_DIR, 'roaring.c')],
        'cflags': c_compile_args,
    },
)]

setup(
    name='pyroaring',
    ext_modules=[pyroaring_module],
    libraries=libraries,
    package_data={'pyroaring': ['py.typed', '__init__.pyi']},
    packages=['pyroaring'],
    version=VERSION,
    description='Library for handling efficiently sorted integer sets.',
    long_description=long_description,
    setup_requires=['cython>=3.0.2'],
    url='https://github.com/Ezibenroc/PyRoaringBitMap',
    author='Tom Cornebize',
    author_email='tom.cornebize@gmail.com',
    license='MIT',
    classifiers=[
        'License :: OSI Approved :: MIT License',
        'Intended Audience :: Developers',
        'Operating System :: POSIX :: Linux',
        'Operating System :: MacOS :: MacOS X',
        'Operating System :: Microsoft :: Windows',
        'Programming Language :: Python :: 3.9',
        'Programming Language :: Python :: 3.10',
        'Programming Language :: Python :: 3.11',
        'Programming Language :: Python :: 3.12',
        'Programming Language :: Python :: 3.13',
        'Programming Language :: Python :: 3.14',
        'Programming Language :: Python :: 3.15',
    ],
)
