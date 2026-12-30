#!/usr/bin/env bash
# packaging/version-set.sh in a repository of its own, with an origin next to it; $1 is the source directory
set -uo pipefail
src="$1" dir="$(mktemp -d)" bad=0
trap 'rm -rf "$dir"' EXIT
dir="$(cd "$dir" && pwd -P)"
# neither the settings nor the repository of whoever runs this
unset GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE
export HOME="$dir" GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_NOSYSTEM=1
export GIT_AUTHOR_NAME=test GIT_AUTHOR_EMAIL=test@example.com GIT_COMMITTER_NAME=test GIT_COMMITTER_EMAIL=test@example.com

set_version() { bash packaging/version-set.sh "$@" <<< "${answer-y}"; }
fresh() {
    rm -rf "$dir/repo" "$dir/origin.git"; mkdir -p "$dir/repo/packaging"; cd "$dir/repo" || exit 1
    cp "$src/packaging/version-set.sh" packaging/
    sed -E 's/^( +VERSION +)[0-9.]+/\11.2.10/' "$src/CMakeLists.txt" > CMakeLists.txt
    sed -E 's/("version-string": ")[^"]*/\11.2.10/' "$src/vcpkg.json" > vcpkg.json
    git init -q --bare "$dir/origin.git"
    git init -q .; git symbolic-ref HEAD refs/heads/main
    git add .; git commit -q -m first; git remote add origin "$dir/origin.git"; git push -q origin main
}
state() { cat CMakeLists.txt vcpkg.json; git status --porcelain; git rev-parse HEAD; git tag; git ls-remote origin; }
check() { [[ "$2" == "$3" ]] || { echo "FAILED $1: '$2' instead of '$3'"; bad=1; }; }
refused() {   # why, then the arguments
    local why="$1" was says; shift
    was="$(state)"
    if says="$(set_version "$@" 2>&1)"; then echo "FAILED: takes '$*'"; bad=1; fi
    [[ "$says" == *"$why"* ]] || { echo "FAILED '$*': says '$says', not '$why'"; bad=1; }
    check "nothing changes with '$*'" "$(state)" "$was"
}

for to in 1.2.11 1.3.0 1.10.0 2.0.0 10.0.0; do
    fresh; set_version 1.2.10 "$to" > /dev/null; check "to $to" $? 0
    check "CMakeLists.txt" "$(grep -E '^ +VERSION ' CMakeLists.txt)" "    VERSION $to"
    check "vcpkg.json" "$(grep version-string vcpkg.json)" "  \"version-string\": \"$to\","
    check "only that" "$(git show --format=%s --numstat | tr '\t\n' '  ')" "bump $to  1 1 CMakeLists.txt 1 1 vcpkg.json "
    check "nothing left" "$(git status --porcelain)" ""
    check "the tag" "$(git cat-file -t "v$to") $(git rev-parse "v$to^{}")" "tag $(git rev-parse HEAD)"
    check "main on origin" "$(git ls-remote origin refs/heads/main | cut -f1)" "$(git rev-parse HEAD)"
    check "the tag on origin" "$(git ls-remote origin "refs/tags/v$to" | cut -f1)" "$(git rev-parse "v$to")"
done

fresh
for to in 1.2.9 1.2.1 1.1.99 0.9.9; do refused "is before" 1.2.10 "$to"; done
for to in 1.3 1.3.0.0 v1.3.0 1.3.0-rc.1 1.3.0+a 1.03.0 1.3.x '' '1.3.0 '; do refused "is not a version" 1.2.10 "$to"; done
refused "is the version it has" 1.2.10 1.2.10
refused "has version 1.2.10, not 1.2.9" 1.2.9 1.3.0
refused "usage" 1.3.0
refused "usage"
git tag v1.3.0;                                              refused "a tag v1.3.0 already" 1.2.10 1.3.0
git push -q origin v1.3.0; git tag -d v1.3.0 > /dev/null;    refused "on origin already" 1.2.10 1.3.0
echo x > new;                                                refused "not committed" 1.2.10 1.4.0
git add new; git commit -q -m local;                         refused "not the same as on origin" 1.2.10 1.4.0
fresh; git checkout -q -b other;                             refused "has to be main" 1.2.10 1.4.0
fresh; sed 's/1\.2\.10/1.2.8/' vcpkg.json > x; mv x vcpkg.json; git commit -q -a -m differ; git push -q origin main
refused "vcpkg.json has version 1.2.8" 1.2.10 1.4.0
fresh; printf '#!/bin/sh\nexit 1\n' > "$dir/origin.git/hooks/pre-receive"; chmod +x "$dir/origin.git/hooks/pre-receive"
refused "everything is as before" 1.2.10 1.4.0
# only the tag is refused, so main must not get there either
fresh; printf '#!/bin/sh\ncase "$1" in refs/tags/*) exit 1;; esac\n' > "$dir/origin.git/hooks/update"; chmod +x "$dir/origin.git/hooks/update"
refused "everything is as before" 1.2.10 1.4.0
fresh; git remote set-url origin "$dir/nowhere.git";         was="$(git rev-parse HEAD)"
set_version 1.2.10 1.4.0 > /dev/null 2>&1; check "no origin" "$? $(git rev-parse HEAD)" "1 $was"

fresh
for answer in n '' no x; do refused "nothing was changed" 1.2.10 1.4.0; done
unset answer
if bash packaging/version-set.sh 1.2.10 1.4.0 < /dev/null > /dev/null 2>&1; then echo "FAILED: goes on without an answer"; bad=1; fi
check "without an answer" "$(git tag)$(git status --porcelain)" ""

fresh
{ sleep 1; echo mine >> vcpkg.json; echo y; } | bash packaging/version-set.sh 1.2.10 1.4.0 > /dev/null 2>&1; check "changed during the question" "$?" 1
check "the change is kept" "$(tail -1 vcpkg.json) $(git tag)" "mine "

# the push arrives, but its answer does not: a git push that fails afterwards
real="$(command -v git)"
lost() {   # what happens after the push
    mkdir -p "$dir/bin"
    printf '#!/bin/sh\n"%s" "$@" || exit\nif [ "$1" = push ]; then %s; exit 1; fi\n' "$real" "$1" > "$dir/bin/git"
    chmod +x "$dir/bin/git"
    says="$(PATH="$dir/bin:$PATH" set_version 1.2.10 1.4.0 2>&1)"; code=$?
    rm -r "$dir/bin"
    check "the error of a lost answer" "$code" 1
    check "the tag is kept" "$(git tag)" "v1.4.0"
    check "the commit is kept" "$(git log -1 --format=%s) $(git status --porcelain)" "bump 1.4.0 "
    [[ "$says" != *"as before"* ]] || { echo "FAILED: says '$says'"; bad=1; }
}
fresh; lost true
[[ "$says" == *"v1.4.0 is on origin"* ]] || { echo "FAILED: says '$says'"; bad=1; }
check "on origin as well" "$(git ls-remote origin refs/heads/main | cut -f1)" "$(git rev-parse HEAD)"
fresh; lost "mv '$dir/origin.git' '$dir/away.git'"; rm -rf "$dir/away.git"
[[ "$says" == *"cannot be reached"* ]] || { echo "FAILED: says '$says'"; bad=1; }
exit $bad
