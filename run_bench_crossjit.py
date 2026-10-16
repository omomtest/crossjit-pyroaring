import json
import os
from pathlib import Path
import random
import subprocess
import sys


baseline, adapted, output = sys.argv[1:]
configurations = {'original': (baseline, '1'), 'off': (adapted, '0'),
                  'on': (adapted, '1')}
runs = [(configuration, repetition) for configuration in configurations
        for repetition in range(5)]
random.Random(1729).shuffle(runs)
results = []
for configuration, repetition in runs:
    directory, switch = configurations[configuration]
    environment = dict(os.environ, PYTHONPATH=str(Path(directory).resolve()),
                       PYTHONDONTWRITEBYTECODE='1', PYTHON_JIT='1',
                       PYTHON_JIT_CROSSJIT=switch, PYTHON_JIT_STRESS='1', OMP_NUM_THREADS='1',
                       OPENBLAS_NUM_THREADS='1', MKL_NUM_THREADS='1')
    process = subprocess.run([sys.executable, str(Path(__file__).with_name('bench_crossjit.py'))],
                             env=environment, capture_output=True, text=True, check=True)
    results.append({'configuration': configuration, 'repetition': repetition,
                    'rows': json.loads(process.stdout)})
    Path(output).write_text(json.dumps(results, indent=2))
    print(configuration, repetition, 'complete', flush=True)
