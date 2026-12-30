# An agent image with minisim installed, so mmcp can run inside the sandbox.
#
#   docker build -t minisim-agent --build-arg BASE=<agent image> examples/noca
#
# BASE is the MCP client's own agent image (for NOCA, ghcr.io/nvidia/noca:latest,
# Ubuntu 24.04). Build it locally and do not push or redistribute the result:
# the base image carries other projects' packages under their own licences.
ARG BASE
FROM ${BASE}
ARG MINISIM_VERSION=0.1.1
USER root
ADD https://github.com/tonythetiger168/minisim/releases/download/v${MINISIM_VERSION}/minisim_${MINISIM_VERSION}_amd64.deb /tmp/minisim.deb
RUN apt-get update \
 && apt-get install -y --no-install-recommends /tmp/minisim.deb \
 && rm -rf /var/lib/apt/lists/* /tmp/minisim.deb \
 && mkdir -p /work && chown 10001:10001 /work \
 && mmcp -list > /dev/null
USER 10001
WORKDIR /work
