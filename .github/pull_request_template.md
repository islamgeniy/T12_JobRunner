## Component and owner

- Component: <!-- Protocol, client and server / Scheduler and policy / Worker and limits / Durability and recovery / Operations and report / Testing and load -->
- Owner:
- Branch → `main`
- Closes #<!-- issue number, if this PR finishes one -->

## What was done

<!-- 2–5 points in plain words -->
-

## How to check

<!-- The exact commands the reviewer runs to repeat the check -->
```sh
make
./server 5000 &
./worker 127.0.0.1 5000 1 &
./client 127.0.0.1 5000 submit "echo hello" 10
```

Expected result:

## Which tests (rows 1–13) pass now

<!-- for example: 1, 2, 3, 9 -->

## Author checklist

- [ ] `make` builds on Ubuntu without errors
- [ ] The branch is up to date with `main` (`git fetch origin && git merge origin/main`), no conflicts
- [ ] I changed only my own files (or changes to other files were agreed with their owner: who — )
- [ ] `src/net.h` and `src/journal.h` are unchanged
- [ ] No zombie processes (`ps -o pid,ppid,stat,comm` shows no `Z`)
- [ ] The number of open files does not grow (`ls /proc/<pid>/fd | wc -l` before and after)
- [ ] The client output matches the contract in the README character for character
- [ ] I can explain every line of this code at the fair

## Reviewer checklist (filled in by the reviewer)

- [ ] Built and ran it myself
- [ ] Checked together with: <!-- name of the second member -->
- [ ] Checked on two machines (2 laptops or 2 VMs)

## Notes / known problems

<!-- what does not work yet or will be done in the next PR -->
