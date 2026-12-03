# Security Policy

## This server runs any command it is given

The job runner is a course project. By design, **any client that can reach the server can run any shell command on every connected worker**, as the worker's user. There is no login, no password and no encryption. Therefore:

- Run the server and workers only on your own machines or virtual machines, on a private network (home Wi-Fi, a phone hotspot, a bridged or host-only VM network).
- Never open the server port to the internet (no port forwarding, no public cloud host).
- Run workers as an ordinary user, never as `root`.
- Stop the server and workers when you are not testing.

## Supported version

Only the latest commit on `main` is maintained, until the end of the course (December 2026).

## Reporting a problem

If you find a bug that could hurt a machine running this code (for example, a way to crash the server, leak file descriptors or leave processes running after a job is killed):

1. Do **not** open a public issue with the details.
2. Report it privately: GitHub **Security → Report a vulnerability** on this repository, or a direct message to the team leader (Islam).
3. Include the commands to reproduce it and what you expected to happen.

We will answer within three days.

## Secrets

The repository must never contain passwords, tokens or private keys. Generated files (`server`, `worker`, `client`, `jobs.log`, `out/`) are kept out by `.gitignore`.
