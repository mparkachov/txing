FROM docker.io/library/python:3.12-slim-bookworm AS tunnel-client-release
ADD --checksum=sha256:eb2613d8d6dbcfdb6ed1babf9e7cedb031a4294e9ebddeead74b59621a06787a \
    https://github.com/openai/tunnel-client/releases/download/v0.0.23/tunnel-client-v0.0.23-linux-arm64.zip \
    /tmp/tunnel-client.zip
RUN python -m zipfile -e /tmp/tunnel-client.zip /opt/tunnel-client \
    && chmod 0755 /opt/tunnel-client/tunnel-client /opt/tunnel-client/cloudflared

FROM docker.io/library/python:3.12-slim-bookworm AS qualification
COPY --from=tunnel-client-release /opt/tunnel-client/ /opt/tunnel-client/
RUN python -m pip install --no-cache-dir 'mavlink-mcp==0.1.4' \
    && python -m pip check
ENV PATH="/opt/tunnel-client:${PATH}"
USER 10001:10001
ENTRYPOINT ["tunnel-client", "run", "--mcp.stdio-failure-policy=exit", "--mcp.command"]
CMD ["env -i PATH=/usr/local/bin:/usr/bin:/bin mavlink-mcp --transport stdio --backend fake"]

FROM qualification AS passive
USER root
COPY passive_startup.py /tmp/passive_startup.py
RUN python -B /tmp/passive_startup.py && rm /tmp/passive_startup.py
USER 10001:10001
RUN --mount=type=bind,source=passive_backend_smoke.py,target=/tmp/passive_backend_smoke.py \
    python -B /tmp/passive_backend_smoke.py

FROM qualification AS standard
