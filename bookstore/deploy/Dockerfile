# syntax=docker/dockerfile:1
FROM node:22-bookworm-slim AS frontend
WORKDIR /build
COPY bookstore/frontend/package.json bookstore/frontend/package-lock.json ./
RUN --mount=type=secret,id=build_ca,required=false \
    if [ -s /run/secrets/build_ca ]; then export NODE_EXTRA_CA_CERTS=/run/secrets/build_ca; fi; \
    npm ci --strict-ssl=true --no-audit --no-fund
COPY bookstore/frontend/ ./
RUN npm run build

FROM python:3.12-slim-bookworm AS runtime
ENV PYTHONDONTWRITEBYTECODE=1 PYTHONUNBUFFERED=1 \
    PIP_DISABLE_PIP_VERSION_CHECK=1 \
    BOOKSTORE_DATA_DIR=/data DJANGO_FRONTEND_ROOT=/app/frontend/dist \
    PIPELINE_EPB_TOOLS_DIR=/app/epb-tools
WORKDIR /app/backend
RUN --mount=type=secret,id=build_ca,required=false \
    set -eu; \
    apt_ca_option=''; \
    if [ -s /run/secrets/build_ca ]; then apt_ca_option='-oAcquire::https::CaInfo=/run/secrets/build_ca'; fi; \
    apt-get $apt_ca_option update && \
    apt-get $apt_ca_option install -y --no-install-recommends poppler-utils fonts-noto-cjk libseccomp2 && \
    rm -rf /var/lib/apt/lists/*
COPY bookstore/backend/requirements.txt /app/requirements.txt
RUN --mount=type=secret,id=build_ca,required=false \
    if [ -s /run/secrets/build_ca ]; then export PIP_CERT=/run/secrets/build_ca; fi; \
    python -m pip install --no-cache-dir -r /app/requirements.txt
COPY --chown=10001:10001 bookstore/backend/ /app/backend/
COPY --chown=10001:10001 bookstore/deploy/ /app/deploy/
COPY --chown=10001:10001 firmware/tools/epb/epb_tool.py firmware/tools/epb/batch_convert.py /app/epb-tools/
COPY --chown=10001:10001 --from=frontend /build/dist /app/frontend/dist
RUN groupadd --gid 10001 bookstore && \
    useradd --uid 10001 --gid bookstore --no-create-home --shell /usr/sbin/nologin bookstore
USER 10001:10001
EXPOSE 8000
ENTRYPOINT ["python", "/app/deploy/container_entry.py"]
CMD ["web"]
