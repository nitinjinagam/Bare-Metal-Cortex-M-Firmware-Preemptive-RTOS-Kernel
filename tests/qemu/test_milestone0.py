import subprocess
import time
import sys
import os

QEMU_EXE = "qemu-system-arm"
GDB_EXE = r"C:\ProgramData\chocolatey\lib\gcc-arm-embedded\tools\gcc-arm-none-eabi-10.3-2021.10\bin\arm-none-eabi-gdb.exe"
ELF_PATH = r"build\kernel.elf"
CMD_PATH = r"tests\qemu\m0_gdb.cmd"

def main():
    if not os.path.exists(ELF_PATH):
        print(f"Error: {ELF_PATH} not found.")
        sys.exit(1)

    print("Starting QEMU in gdb debug mode...")
    qemu_cmd = [
        QEMU_EXE,
        "-machine", "lm3s6965evb",
        "-kernel", ELF_PATH,
        "-nographic",
        "-s", "-S"
    ]
    qemu_proc = subprocess.Popen(qemu_cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)

    try:
        # Give QEMU time to open the GDB socket
        time.sleep(1.0)

        print("Running GDB batch verification...")
        gdb_cmd = [
            GDB_EXE,
            "--batch",
            "-x", CMD_PATH,
            ELF_PATH
        ]
        gdb_result = subprocess.run(gdb_cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=15)
        print("=== GDB OUTPUT ===")
        print(gdb_result.stdout)
        print("==================")

        # Verification checks
        out = gdb_result.stdout
        assert "Breakpoint 1, Reset_Handler" in out, "Failed to hit Reset_Handler breakpoint!"
        assert "Breakpoint 2, main" in out, "Failed to hit main breakpoint!"
        assert "$1 = 0xdeadbeef" in out, "g_test_data was not initialized to 0xDEADBEEF!"
        assert "$2 = 0x0" in out, "g_test_bss was not zero-initialized!"
        assert "$3 = 0xdeadbef0" in out, "g_test_data was not incremented to 0xDEADBEF0!"
        assert "$4 = 0xcafebabe" in out, "g_test_bss was not updated to 0xCAFEBABE!"

        print("\n>>> ALL MILESTONE 0 ACCEPTANCE CHECKS PASSED SUCCESSFULLY! <<<\n")

    finally:
        qemu_proc.terminate()
        try:
            qemu_proc.wait(timeout=2)
        except subprocess.TimeoutExpired:
            qemu_proc.kill()

if __name__ == "__main__":
    main()
