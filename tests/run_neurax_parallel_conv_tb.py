"""Run the banked-weight, four-MAC convolution RTL tests with GHDL."""

from pathlib import Path
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
DESIGN_FILES = [
    "hardware/hdl/FPGA_accelerator.vhd",
    "hardware/hdl/convolution_block.vhd",
    "tests/neurax_parallel_conv_tb.vhd",
]


def run(*args):
    subprocess.run(args, cwd=ROOT, check=True)


def main():
    with tempfile.TemporaryDirectory(prefix="neurax-parallel-ghdl-") as workdir:
        workdir = str(Path(workdir))
        for source in DESIGN_FILES:
            run("ghdl", "-a", "--std=93", f"--workdir={workdir}", source)

        for entity in ("neurax_parallel_conv_tb", "neurax_parallel_accel_tb"):
            run("ghdl", "-e", "--std=93", f"--workdir={workdir}", entity)

        run(
            "ghdl", "-r", "--std=93", f"--workdir={workdir}",
            "neurax_parallel_conv_tb", "--assert-level=error", "--stop-time=10us",
        )
        for output_channels in (1, 2, 3, 4, 5, 8, 16):
            run(
                "ghdl", "-r", "--std=93", f"--workdir={workdir}",
                "neurax_parallel_accel_tb",
                f"-gTEST_OUTPUT_CHANNELS={output_channels}",
                "--assert-level=error", "--stop-time=10us",
            )


if __name__ == "__main__":
    main()
