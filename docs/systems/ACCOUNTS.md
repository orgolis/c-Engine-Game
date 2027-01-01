# Accounts, groups and shared projects

**Not switched on yet.** All of it is built and tested against a pretend server; signing in with
GitHub still has to be allowed at the real one. Until then the editor shows the window only when
it is started with `GWS_ACCOUNTS=1`.

One account for the Hub and the editor. In the editor: **View > Account and Groups**. In the
Hub: the pages **Groups** and **Account**. Everything else works without an account.

## Using it

1. **Sign in with GitHub.** The browser opens, and the first time makes the account. Who has no
   GitHub account can sign in with a mail address and a code; shared projects need GitHub.
2. **Make a group** and invite people, by their name in WorldShaper or by mail address. They see
   the invitation under Groups. Members work on the projects, admins invite and take out
   members, owners can do everything.
3. **Share a project.** It becomes a private repository on the GitHub account of whoever shares
   it, and the group sees it.
4. **Download** it on another computer with one click, then **Get newest** and **Send changes**.

Where two people changed different parts of a file, both are kept. Where they changed the same
part, nothing happens until somebody says whose version counts. The other one stays in the
history.

**Git** has to be installed ([Git for Windows](https://git-scm.com/download/win) has all that is
needed). It signs in to GitHub by itself the first time.

**Large files** go through Git LFS: textures, models, sounds and the like by their kind, and
every other file over 50 MB by its name. GitHub gives each account an allowance for them per
month; when it is used up, the Hub says so.

## How it is built

| Part | Where |
|---|---|
| Sign-in, groups, invitations | `editor/src/online/account.*` |
| Downloading and sending | `editor/src/online/repository.*` |
| What one sees | `editor/src/online/account_page.*`, `editor/src/account_window.cpp` |
| Tables, and who may do what | `supabase/migrations/` in the Hub's repository |

- The folder `online/` is the same in both repositories. Change it in the Hub's first, where its
  tests are (`tests/online_check.py`), and copy it over.
- Sign-in, groups and the list of projects are at Supabase. Nobody writes a table there: every
  change is a function that checks who is asking. The key in the program only says which
  project is meant.
- What is kept on the computer is one key that gets a new pass, in the Windows Credential
  Manager. It works once; a lock keeps the Hub and the editor from using it at the same time.
- The server has no key to anybody's repository. Git works with the person's own rights. The
  owner's Hub or editor lets in on GitHub who joined a group, and out who left it, the next
  time it is open.
- Tests and runs without a person: `GWS_ONLINE_DISABLE=1` switches the window off.
  `GWS_ACCOUNT_SERVER`, `GWS_ACCOUNT_STORE`, `GWS_GITHUB_API` and `GWS_GIT_BASE` point it at a
  pretend server.
