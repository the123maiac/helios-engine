FROM python:3.12-slim

LABEL org.opencontainers.image.source="https://github.com/the123maiac/helios-engine"
LABEL org.opencontainers.image.title="helios-engine-tools"
LABEL org.opencontainers.image.description="Helios Engine AI Agent CLI, MCP server, and offline scene/voxel toolkit"

WORKDIR /helios

COPY tools/ /helios/tools/
COPY docs/scene.schema.json /helios/docs/scene.schema.json
COPY docs/BEGINNERS_GUIDE.md /helios/docs/BEGINNERS_GUIDE.md
COPY docs/LUAU_API.md /helios/docs/LUAU_API.md
COPY docs/MULTIPLAYER_GUIDE.md /helios/docs/MULTIPLAYER_GUIDE.md
COPY assets/scenes/ /helios/assets/scenes/
COPY assets/prefabs/ /helios/assets/prefabs/
COPY assets/scripts/ /helios/assets/scripts/
COPY assets/world/ /helios/assets/world/
COPY README.md /helios/README.md

ENTRYPOINT ["python", "/helios/tools/helios_cli.py"]
CMD ["doctor", "--pretty"]
