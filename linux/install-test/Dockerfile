# Boots systemd so script/linux/install.sh and the hardened unit run for real.
#   docker build -t tgairlock-systemd -f linux/install-test/Dockerfile linux
#   docker run -d --name tgairlock-systemd --privileged --cgroupns=host \
#     -v /sys/fs/cgroup:/sys/fs/cgroup:rw -v "$PWD:/repo:ro" tgairlock-systemd
#   docker exec tgairlock-systemd sh /repo/linux/install-test/run.sh
FROM tgairlock-linux-dev
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      systemd systemd-sysv sudo && rm -rf /var/lib/apt/lists/*
# net.core.wmem_max is global to the host kernel: the test records the
# install's setting instead of changing the host.
RUN printf '#!/bin/sh\necho "$@" >> /var/log/sysctl-calls\n' > /usr/local/sbin/sysctl && chmod +x /usr/local/sbin/sysctl
STOPSIGNAL SIGRTMIN+3
CMD ["/sbin/init"]
