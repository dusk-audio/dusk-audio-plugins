"""Run independent render gates in separate processes and print in suite order."""
import os
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

GATES = """
sched pitch env reverb arp arp_seq filter_stability accuracy fx_reenable param_robust
lfo_sync modulation lfo_depth cosmos acid stuck sustain handover polyat steal oracle_chord legato
zipper user_preset latency wheelmod drift sync_alias polymod_law noise oracle_alias sync_toggle
mono_modular_alias os_rate prism_response
""".split()


def run(gate):
    return subprocess.run([sys.executable, gate + "_gate.py"], cwd=os.path.dirname(os.path.abspath(__file__)),
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT)


def main():
    failed = False
    with ThreadPoolExecutor(max_workers=int(os.environ.get("SC_GATE_JOBS", "4"))) as pool:
        for gate, result in zip(GATES, pool.map(run, GATES)):
            print(f"\n########## {gate}_gate ##########", flush=True)
            sys.stdout.buffer.write(result.stdout)
            sys.stdout.flush()
            if result.returncode:
                print(f"{gate}_gate exited {result.returncode}", flush=True)
                failed = True
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
