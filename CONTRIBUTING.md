# How we work with git

## Branches and rules

- **`main`** holds only checked code. **Nobody pushes to `main` directly**, the team leader included.
- Everyone has their own branch (see [OWNERS.md](OWNERS.md)) and works only in it.
- A finished piece gets into `main` only through a **pull request** (PR, a request to merge a branch). The team leader reviews it and tests it together with one more member on two machines. A PR is merged only after that review.
- Commit **often and in small pieces**. The git history shows that the work went on for weeks, not one night before the deadline.
- Keep PRs small, one every few days, not one huge PR at the end.
- Merge a PR only with the **Create a merge commit** button. We do not squash, so the history is kept.

## Getting started (once)

```sh
git clone https://github.com/islamgeniy/T12_JobRunner.git
cd T12_JobRunner
git switch <my-branch>                     # for example: git switch worker
git config commit.template .gitmessage     # turn on the commit template
git config pull.rebase false
```

If `git push` asks for a password: GitHub does not accept your normal password. Run `gh auth login` (GitHub CLI) or create a Personal Access Token in Settings → Developer settings.

## Every day

```sh
git switch <my-branch>
git pull                           # get the latest changes of your branch
# ... write code ...
git status                         # what has changed
git add src/worker.c               # add specific files, not everything
git commit                         # the template opens, fill it in
git push
```

Do not commit personal files (notes, scripts) and do not add them to the shared `.gitignore`: put them into `.git/info/exclude` of your own copy.

## Getting new changes from `main` into your branch

When the team leader has merged something into `main` (for example, the protocol), everyone brings it into their branch:

```sh
git fetch origin
git merge origin/main
git push
```

If git reports a conflict (both sides changed the same place): open the file in VSCodium, choose the right version, then run `git add <file>` and `git commit`. If you cannot sort it out, write to the owner of the file.

## How to make a pull request

1. Push your branch (`git push`).
2. On GitHub: **Pull requests** tab → **New pull request** → base: `main`, compare: your branch.
3. The description is filled in from the template. Fill in every item.
4. The reviewer is the team leader (Islam). For a PR from `protocol-client` (the leader's own branch) the reviewer is any other member.
5. Fix review comments with new commits in the same branch. The PR updates by itself.
6. If the PR finishes an issue, write `Closes #<issue number>` in the description, so the issue closes when the PR is merged.

## Git cheat sheet

| Command | What it does |
|---------|--------------|
| `git status` | what has changed and which branch you are on |
| `git log --oneline --graph --all` | the commit tree of all branches |
| `git switch <branch>` | go to a branch |
| `git diff` | changes not yet added with `add` |
| `git restore <file>` | throw away uncommitted changes in a file (cannot be undone) |
| `git stash` / `git stash pop` | put changes aside for a while / bring them back |
