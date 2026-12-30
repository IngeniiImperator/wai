# Documentation Note: Manual Unprivileged Keyring Setup for `apt.devkitpro.org` Behind Cloudflare WAF

- **Target Repository:** `devkitPro/general-tools` / devkitPro `pacman` APT installation documentation
- **Affected Endpoint:** `https://apt.devkitpro.org/devkitpro-pub.gpg`
- **Target Distros:** Debian / Ubuntu (`amd64` / `arm64`)

## Motivation

Security-hardened developer workstations and CI environments often prohibit piping remote shell scripts directly into `sudo bash` (such as `install-devkitpro-pacman`). Administrators who instead fetch `https://apt.devkitpro.org/devkitpro-pub.gpg` manually with standard `curl` or `wget` hit an undocumented `HTTP 403 Forbidden` from the Cloudflare WAF fronting `apt.devkitpro.org`.

Documenting the required User-Agent (`-U "dkp apt"`, matching upstream's `install-devkitpro-pacman` script) alongside the expected SHA-256 digest and GPG fingerprint lets security-conscious users provision `devkitpro-pacman` cleanly and audibly without executing an uninspected root bootstrapper.

## Symptom

Default `curl` or `wget` requests to `apt.devkitpro.org` are rejected by Cloudflare WAF:

```bash
wget https://apt.devkitpro.org/devkitpro-pub.gpg
# HTTP request sent, awaiting response... 403 Forbidden
```

Once configured in APT, `Debian APT-HTTP/1.3` requests succeed natively; only the initial manual key fetch requires the `dkp apt` User-Agent.

## Recommended Manual Provisioning Procedure

Run the download and cryptographic verification as an unprivileged `<BUILD_USER>`:

```bash
wget -U "dkp apt" -O ~/devkitpro-pub.gpg https://apt.devkitpro.org/devkitpro-pub.gpg

sha256sum ~/devkitpro-pub.gpg
# Expected SHA-256:
# 534ce02efac65851a80e542b915d1650047c3c6df43c7e20be1375dfa9ab247f

gpg --show-keys --with-fingerprint ~/devkitpro-pub.gpg
# Expected GPG fingerprint:
# EF43 0A2C 8815 36E3 E3CD  3D98 C9D6 72AF 4128 A2F1
```

After verifying both the SHA-256 digest and GPG fingerprint, install the keyring with explicit `root:root` ownership and `0644` permissions, add the keyring-scoped APT source (`signed-by=`), and install `devkitpro-pacman` and `wii-dev`:

```bash
sudo install -d -m 0755 -o root -g root /usr/share/keyring
sudo install -m 0644 -o root -g root ~/devkitpro-pub.gpg /usr/share/keyring/devkitpro-pub.gpg
printf 'deb [signed-by=/usr/share/keyring/devkitpro-pub.gpg] https://apt.devkitpro.org stable main\n' | \
  sudo tee /etc/apt/sources.list.d/devkitpro.list >/dev/null
sudo chmod 0644 /etc/apt/sources.list.d/devkitpro.list

sudo apt update
sudo apt install devkitpro-pacman
sudo dkp-pacman -Syu
sudo dkp-pacman -S wii-dev
```

Finally, load `/etc/profile.d/devkit-env.sh` in unprivileged `<BUILD_USER>` shells and keep `/opt/devkitpro` owned by `root:root`:

```bash
source /etc/profile.d/devkit-env.sh
```

## Notes for Maintainers

- Using `[signed-by=/usr/share/keyring/devkitpro-pub.gpg]` avoids deprecated `apt-key add` and limits trust for the devkitPro signing key strictly to `apt.devkitpro.org`.
- Verified on Ubuntu `24.04.5` LTS (unprivileged `<BUILD_USER>`, `ufw`-restricted egress).
