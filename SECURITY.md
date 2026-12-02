# Security policy

## Reporting a vulnerability

Report it privately through GitHub:
<https://github.com/xymon-monitoring/xymon/security/advisories/new>
(the repository's **Security** tab, **Report a vulnerability**).

Do not report it on the mailing list (xymon@xymon.com), in a public issue or in a
pull request: they are public.

Please include:

- the affected versions, and the component (server, client, a CGI, the network protocol);
- the preconditions: configuration, and what access the attacker needs;
- the steps to reproduce, or a proof of concept;
- the impact;
- any disclosure deadline you work to.

The maintainers answer in the advisory, work out a fix there, and publish the
advisory with the release that carries it. Reporters are credited unless they ask
not to be.

**What we can promise.** Xymon is maintained by a very small team. We read every
report and take security seriously, but we cannot promise a response or a fix
within a fixed time: a change reaches a release only after a second maintainer has
reviewed it, and reviewer time is the limit. If you set a disclosure deadline we
cannot meet, tell us early -- we will say so honestly rather than go quiet.

**While a fix is prepared.** We hold the details private until the fix is ready and
a release date is set -- never open-ended. Please keep the report private until
that release; we agree the date with you.

## Coordinated release

When a fix is ready we coordinate so a patched version is available when the
problem becomes public:

- we notify the downstream packagers (Debian, the BSD ports, and others) shortly
  before the release, with only what they need to ship -- the patch, the affected
  versions, the date, and the CVE, not the exploit;
- the source release, the advisory, and the packaged updates are meant to land
  together.

A vulnerability already public is the exception: nothing is left to embargo, so we
release and publish the advisory as fast as we can.

## Supported versions

Fixes go into `main` and the next release. Older releases are not patched; the fix
is for the packagers to backport.

**Platform coverage.** Xymon builds on many systems (AIX, HP-UX, Solaris, the BSDs,
macOS, Linux), and our automated coverage across them is still being built out. An
advisory or release says which platforms a fix was verified on; where we could not
verify one, it says so rather than imply full coverage.
