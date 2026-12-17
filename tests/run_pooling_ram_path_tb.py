"""Run the self-checking GHDL pooling RAM-path and iterative-divider tests."""

from pathlib import Path
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
DESIGN_FILES = [
    "hardware/hdl/FPGA_accelerator.vhd",  # Declares the accel_types package.
    "hardware/hdl/pooling_block.vhd",
    "tests/pooling_ram_path_tb.vhd",
    "tests/pooling_average_divider_tb.vhd",
]
TEST_ENTITIES = (
    "pooling_ram_path_tb",
    "pooling_average_divider_tb",
)


def run(*args, cwd):
    subprocess.run(args, cwd=cwd, check=True)


def main():
    with tempfile.TemporaryDirectory(prefix="neurax-pooling-ghdl-") as workdir:
        for source in DESIGN_FILES:
            run(
                "ghdl", "-a", "--std=93", f"--workdir={workdir}", source,
                cwd=ROOT,
            )

        for entity in TEST_ENTITIES:
            run("ghdl", "-e", "--std=93", f"--workdir={workdir}", entity, cwd=ROOT)
            if entity == "pooling_average_divider_tb":
                for pool_size in range(1, 9):
                    run(
                        "ghdl", "-r", "--std=93", f"--workdir={workdir}", entity,
                        f"-gPOOL_SIZE={pool_size}", "--assert-level=error",
                        "--stop-time=20us", cwd=ROOT,
                    )
            else:
                run(
                    "ghdl", "-r", "--std=93", f"--workdir={workdir}", entity,
                    "--assert-level=error", "--stop-time=20us", cwd=ROOT,
                )


if __name__ == "__main__":
    main()
