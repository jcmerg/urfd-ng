# Contributing

Questions and bugs go into an issue; a vulnerability goes in private, see [SECURITY.md](SECURITY.md).

## Pull requests

- `main` changes only through a pull request: no direct pushes, no force pushes.
- A pull request is merged when its checks pass: **Build ok** (urfd and tcd with gcc and clang, the dashboard and scripts), **Sanitizers ok** (ThreadSanitizer and Address/UndefinedBehaviorSanitizer runs of two linked reflectors under load) and **CodeQL ok**. A pull request that changes only `docs/` and Markdown files skips the builds; the checks then pass at once.
- One topic per pull request, with a commit message that says what changed and why.
- urfd, tcd and the dashboard share one version, set in [`reflector/Version.h`](reflector/Version.h); the maintainer sets it for a release.
- Docs and examples use placeholders, not real stations: `N0CALL`, DMR ID `1234567`, `URF123`, `example.org`.

## Signed commits

Every commit on `main` has to be signed (GitHub shows it as **Verified**). Signing with the SSH key you already use for GitHub:

```sh
git config --global gpg.format ssh
git config --global user.signingkey ~/.ssh/id_ed25519.pub
git config --global commit.gpgsign true
```

Then add the same public key on GitHub under **Settings > SSH and GPG keys > New SSH key** with the key type **Signing Key** (a key added for authentication only does not verify signatures).

Commits made before that, still unsigned on your branch, can be signed afterwards and pushed again:

```sh
git rebase --exec 'git commit --amend --no-edit -S' origin/main
git push --force-with-lease
```

## License

Contributions are under the license of this repository, the GNU General Public License v3 or later ([LICENSE](LICENSE)).
