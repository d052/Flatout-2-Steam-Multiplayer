"""Send two FlatOut 2 FO14 discovery queries with distinct tokens to 127.0.0.1:23757."""
import socket
import sys
import time


def main() -> None:
    target_ip = sys.argv[1] if len(sys.argv) > 1 else "127.0.0.1"
    q1 = bytes.fromhex(
        "22 00 32 0B D4 97 00 00 00 00 46 4F 31 34 00 00 "
        "00 00 00 00 00 00 18 0C 00 00 14 00 C3 1D A1 B2 "
        "87 3B 16 45"
    )
    q2 = bytes.fromhex(
        "22 00 32 0B D4 97 00 00 00 00 46 4F 31 34 00 00 "
        "00 00 00 00 00 00 18 0C 00 00 15 00 11 22 33 44 "
        "55 66 77 88"
    )
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.sendto(q1, (target_ip, 23757))
    time.sleep(0.2)
    sock.sendto(q2, (target_ip, 23757))
    print(f"Sent 2 FO14 queries to {target_ip}:23757. Check fo2mp.log for full 91-byte host replies.")


if __name__ == "__main__":
    main()
