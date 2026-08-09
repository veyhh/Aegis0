# Aegis0

Aegis0: A multi-layered Ring 0 anti-cheat architecture. Blending C++ kernel drivers, Rust user-mode clients, and Python ML backend for absolute memory and behavioral integrity.

## Layout

| Path       | Ring | Language | Role                                      |
|------------|------|----------|-------------------------------------------|
| `/driver`  | 0    | C++/WDK  | Kernel driver: memory & handle integrity  |
| `/client`  | 3    | Rust     | User-mode broker: IOCTL bridge, scanning  |
| `/backend` | 3    | Python   | ML/telemetry ingest & behavioral analysis |
| `/shared`  | —    | C header | IOCTL protocol shared by driver + client  |
| `/docs`    | —    | —        | Architecture & protocol documentation     |
