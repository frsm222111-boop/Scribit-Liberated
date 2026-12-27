# Dockerfile for Scribit Firmware Compilation Environment
# Headless Docker image for compiling Scribit firmware with Arduino CLI

FROM --platform=linux/amd64 ubuntu:24.04

# Set environment variables
ENV DEBIAN_FRONTEND=noninteractive
ENV PATH="/usr/local/bin:${PATH}"

# Install system dependencies (no unused pip)
RUN apt-get update && apt-get install -y --no-install-recommends \
    curl \
    unzip \
    build-essential \
    ca-certificates \
    python3 \
    python-is-python3 \
    && rm -rf /var/lib/apt/lists/*

ENV ARDUINO_CLI_VERSION=1.3.1
ENV ARDUINO_CLI_SHA256=376428d7d45be640c00812a71612e1742edc2f5f9ee3742a2d6da7870e079588

# Install Arduino CLI from pinned release tarball with SHA-256 verification
RUN curl -fsSL "https://github.com/arduino/arduino-cli/releases/download/v${ARDUINO_CLI_VERSION}/arduino-cli_${ARDUINO_CLI_VERSION}_Linux_64bit.tar.gz" -o /tmp/arduino-cli.tar.gz && \
    echo "${ARDUINO_CLI_SHA256}  /tmp/arduino-cli.tar.gz" | sha256sum -c - && \
    tar -xzf /tmp/arduino-cli.tar.gz -C /usr/local/bin arduino-cli && \
    chmod 0755 /usr/local/bin/arduino-cli && \
    rm -f /tmp/arduino-cli.tar.gz

# Prepare workspace owned by non-root builder user (ubuntu, UID 1000)
RUN mkdir -p /workspace/builds && chown -R ubuntu:ubuntu /workspace

USER ubuntu
ENV ARDUINO_USER_DIR=/home/ubuntu/Arduino
ENV ARDUINO15_DIR=/home/ubuntu/.arduino15

# Create Arduino directories
RUN mkdir -p ${ARDUINO_USER_DIR}/libraries ${ARDUINO15_DIR}/packages

# Install briki:mbc-wb board package.
# NOTE: briki.org's package index URL is DEFUNCT — it now 301-redirects to an HTML page, so
# `core update-index` reads HTML and the install fails ("Platform briki:mbc-wb not found").
# We vendor a known-good copy of the index (boards/package_briki_index.json); the core +
# toolchain ZIPs it references are still live on download.meteca.org.
COPY --chown=ubuntu:ubuntu boards/package_briki_index.json /tmp/package_briki_index.json
RUN arduino-cli config init && \
    arduino-cli config add board_manager.additional_urls file:///tmp/package_briki_index.json && \
    arduino-cli config add board_manager.additional_urls https://dl.espressif.com/dl/package_esp32_dev_index.json && \
    # Retry update-index and install (handles transient meteca.org timeouts)
    for i in 1 2 3; do \
        (arduino-cli core update-index && arduino-cli core install briki:mbc-wb@2.0.0) && break || \
        ([ $i -lt 3 ] && echo "Retry $i/3 (meteca.org timeout)..." && sleep 10) || exit 1; \
    done

# Copy hardware override files
RUN test -f ${ARDUINO15_DIR}/packages/briki/hardware/mbc-wb/2.0.0/tools/partitions/8MB_ffat.csv
COPY --chown=ubuntu:ubuntu ExtraFile/8MB_ffat.csv ${ARDUINO15_DIR}/packages/briki/hardware/mbc-wb/2.0.0/tools/partitions/

RUN test -f ${ARDUINO15_DIR}/packages/briki/hardware/mbc-wb/2.0.0/tools/partitions/8MB_spiffs.csv
COPY --chown=ubuntu:ubuntu ExtraFile/8MB_spiffs.csv ${ARDUINO15_DIR}/packages/briki/hardware/mbc-wb/2.0.0/tools/partitions/

RUN test -f ${ARDUINO15_DIR}/packages/briki/hardware/mbc-wb/2.0.0/cores/samd21/SERCOM.cpp
COPY --chown=ubuntu:ubuntu ExtraFile/SERCOM.cpp ${ARDUINO15_DIR}/packages/briki/hardware/mbc-wb/2.0.0/cores/samd21/

# Set working directory
WORKDIR /workspace

# Default command shows usage
CMD ["arduino-cli", "compile", "--help"]
