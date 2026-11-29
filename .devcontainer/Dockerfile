FROM mcr.microsoft.com/devcontainers/base:bookworm

RUN usermod -l dev -d /home/dev -m vscode \
    && groupmod -n dev vscode \
    && sed -i 's/vscode/dev/g' /etc/sudoers.d/vscode \
    && mv /etc/sudoers.d/vscode /etc/sudoers.d/dev \
    && install -d -m 700 -o dev -g dev /home/dev/.ssh \
    && printf '\ncd /workspaces/SolarPowerMeter\n' >> /home/dev/.bashrc

ENV PATH="/home/dev/.npm-global/bin:${PATH}"
WORKDIR /workspaces/SolarPowerMeter
