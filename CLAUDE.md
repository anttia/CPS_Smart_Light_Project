# Instructions for Claude

This is the final project of the Cyber-Physical Systems course (the lux lamp). The repository is public, and the teacher assesses its commit history.

## Commit author

Before the first commit in each session, set Antti as the author, not Claude:

```
git config user.name "Antti"
git config user.email "987098+anttia@users.noreply.github.com"
```

Check the setting with `git config user.email` before committing. The email is GitHub's noreply address, which links the commits to Antti's account (anttia) without showing a real email address in the public repository. Do not use any other email address.

Do not add a `Co-Authored-By` line or any other AI attribution to commit messages or pull requests.

## Branches and pull requests

Make changes on a branch of their own and open a pull request; never push to `main` directly. Antti reviews and merges it. Never force push to `main`.

## Checks before committing

- Logic test: `cd firmware/lux_lamp/test && gcc -std=c99 -Wall -Wextra -I.. test_lamp_logic.c -lm -o test && ./test`
- Firmware: `arduino-cli compile --fqbn arduino:avr:uno firmware/lux_lamp`
- Dashboard: `python dashboard/dashboard.py --demo`

## Language

Everything in the repository is written in English: code comments, docstrings, documentation, user interface text, file names, commit messages and pull request titles and descriptions.
