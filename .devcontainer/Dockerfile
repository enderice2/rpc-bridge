FROM mcr.microsoft.com/devcontainers/base:trixie

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update

RUN apt-get -y install --no-install-recommends \
	mingw-w64 \
	make \
	git

RUN rm -rf /var/lib/apt/lists/*
