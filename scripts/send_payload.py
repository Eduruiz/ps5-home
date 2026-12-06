#!/usr/bin/env python3
"""Sends an ELF to the PS5 payload loader (no socat needed)."""
import socket
import sys

host, port, path = sys.argv[1], int(sys.argv[2]), sys.argv[3]
with socket.create_connection((host, port), timeout=10) as s:
    s.sendall(open(path, "rb").read())
print(f"sent {path} to {host}:{port}")
