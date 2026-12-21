# Code signing policy

Free code signing provided by SignPath.io, certificate by SignPath Foundation.

This policy applies once Clipper is accepted into the SignPath Foundation open-source programme. Until then, the installer is not signed with that certificate.

## Team roles

- **Authors** (people trusted to change the code without an extra review): TO FILL IN, with a link to the team on GitHub.
- **Reviewers** (every change from someone who isn't an author is reviewed by a team member): [@hvn351191-cmd](https://github.com/hvn351191-cmd).
- **Approvers** (every signing request is approved by a team member before it is signed): [@hvn351191-cmd](https://github.com/hvn351191-cmd).

## Rules we follow

- Only programs built from this repository's source code are signed. Each signed file is built by GitHub Actions from the public source.
- Every team member uses two-step login on GitHub and SignPath.
- Each release is approved by an approver before it is signed.
- Clipper's bundled third-party programs (FFmpeg and mpv) are not signed under this project's certificate. Their licences are in the `licenses` folder.

## Privacy

Clipper's privacy statement is in [PRIVACY.md](PRIVACY.md).
