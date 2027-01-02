# The server manager with the game server, for a machine that runs its services in containers.
# README.md says how to build and start it. The image holds no game files.
FROM python:3.13-slim-bookworm
# The unpacked package from runtime/mw3-re/tools/linux/make-server-package.sh
COPY mw3server /mw3server
COPY server-manager /server-manager
CMD ["python3", "-u", "/server-manager/server_manager.py", "run", "/data/machine.toml"]
