# Voltage Unbalance Nomogram

Interactive recreation of the Soviet-era circular nomogram for the negative-sequence
voltage unbalance factor **K₂U** and its phase angle, computed from line-to-line
voltages (U_AB, U_BC, U_CA). Single static page, no build step, no telemetry.

## What it does

* Drag the operating point on the (U_BC/U_AB, U_CA/U_AB) plane, **or** type the three
  line voltages — the page solves K₂U and the phase angle of the negative-sequence
  voltage in real time.
* Iso-K₂U curves rendered analytically from the symmetrical-components transform.
* GOST 32144-2013 limit zones shaded in (≤ 2 % normal, 2–4 % approaching max, > 4 % out of spec).

## Files

| File                 | Purpose                                       |
|----------------------|-----------------------------------------------|
| `index.html`         | Whole app — HTML + CSS + JS in one file       |
| `Dockerfile`         | nginx:alpine image, ~10 MB                    |
| `nginx.conf`         | gzip, security headers, `/healthz` endpoint   |
| `docker-compose.yml` | Optional — for local testing or compose use   |

## Local sanity check

```bash
docker build -t voltage-nomogram .
docker run --rm -p 8080:80 voltage-nomogram
# open http://localhost:8080
```

Or with compose:

```bash
docker compose up --build
```

## Deploying to Coolify

There are three reasonable paths. Pick whichever matches how you usually deploy.

### 1) Git repository (recommended)

1. Push these four files to a Git repo (GitHub / GitLab / self-hosted Gitea).
2. In Coolify: **+ New → Resource → Public/Private Repository**.
3. **Build Pack:** `Dockerfile`.
4. **Port:** `80`.
5. **Healthcheck path:** `/healthz` (already wired in `nginx.conf`).
6. Attach a domain (Coolify will provision a TLS cert via Let's Encrypt).
7. **Deploy.**

That's it — no env vars, no volumes, no DB.

### 2) Docker Compose service

1. Push the files to a repo.
2. In Coolify: **+ New → Resource → Docker Compose** and point it at the repo.
3. Coolify reads `docker-compose.yml`. Adjust the `ports:` if 8080 is taken on
   the host (or remove it and let Coolify's reverse proxy handle routing).
4. Deploy.

### 3) Pre-built image

If you'd rather build the image once and ship it:

```bash
docker build -t ghcr.io/<your-user>/voltage-nomogram:1.0 .
docker push ghcr.io/<your-user>/voltage-nomogram:1.0
```

In Coolify: **+ New → Resource → Docker Image** → paste the registry URL.
Set the exposed port to `80` and the healthcheck path to `/healthz`.

## Customizing

Everything lives in `index.html`. The two places you'll most likely touch:

* **Visual theme** — CSS variables at the top of the `<style>` block (`--paper`,
  `--ink`, `--accent`, `--iso`, `--radial`, GOST band colours).
* **Iso-curve density** — in the script, `epsList` controls which K₂U values get a
  drawn curve, and the loop `for (let a = 0; a < 360; a += 15)` controls radial-line
  spacing. Drop those numbers to make the chart denser, raise them to declutter.

## Maths in one paragraph

With the positive-sequence reference U₁ = 1 and a complex negative-sequence
component U₂ = ε·e^(jθ), the line-voltage moduli follow from
U_AB = U₁ + U₂, U_BC = a²U₁ + aU₂, U_CA = aU₁ + a²U₂ (a = e^j120°), giving

```
|U_AB|² = 1 + 2ε·cos(θ)         + ε²
|U_BC|² = 1 + 2ε·cos(θ − 120°)  + ε²
|U_CA|² = 1 + 2ε·cos(θ + 120°)  + ε²
```

Holding ε fixed and sweeping θ traces an **iso-K₂U curve** in the
(U_BC/U_AB, U_CA/U_AB) plane — the round-ish ovals on the chart. Holding θ fixed
and sweeping ε traces a **radial line**. The inverse direction (line voltages →
K₂U, θ) reconstructs the line-voltage triangle and runs the symmetrical-components
transform. Forward/inverse round-trip is consistent to machine precision.

Because line voltages always close into a triangle, only the negative sequence
is recoverable — zero-sequence (K₀U) requires phase-to-neutral measurements.

## License

MIT — do whatever you like.
