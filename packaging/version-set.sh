#!/usr/bin/env bash
# Makes a new version of OpenTM, which GitHub then builds and releases:
#
#   packaging/version-set.sh <from> <to>
#
# Changes the version everywhere it is written down, commits that, tags it as
# v<to>, and pushes both to main. If the push is refused, everything is as before.
#
# <from> has to be the version it has now, and <to> must be after it. Both are
# semantic versions of three numbers. CMake takes nothing else in project(), so
# no 1.0.0-rc.1.
# Has to run under the bash 3.2 that macOS ships.
set -euo pipefail

fail() { echo "version-set.sh: $*" >&2; exit 1; }

[[ $# -eq 2 ]] || { echo "usage: version-set.sh <from> <to>, like 0.0.3 0.1.0" >&2; exit 2; }
from="$1" to="$2"

number='(0|[1-9][0-9]{0,8})'
for version in "$from" "$to"; do
    [[ "$version" =~ ^$number\.$number\.$number$ ]] || fail "'$version' is not a version like 1.2.3 (three numbers, without leading zeros, v, or a suffix like -rc.1)"
done

IFS=. read -r from_major from_minor from_patch <<< "$from"
IFS=. read -r to_major to_minor to_patch <<< "$to"
if (( to_major != from_major )); then newer=$(( to_major > from_major ))
elif (( to_minor != from_minor )); then newer=$(( to_minor > from_minor ))
else newer=$(( to_patch > from_patch )); fi
[[ "$from" != "$to" ]] || fail "$to is the version it has"
(( newer )) || fail "$to is before $from"

cd "$(dirname "$0")/.."

# each file with what is around the version there
files=(CMakeLists.txt vcpkg.json)
before=('^([[:space:]]*VERSION[[:space:]]+)' '^([[:space:]]*"version-string":[[:space:]]*")')
after=('([[:space:]]*)$' '(",?[[:space:]]*)$')

# everything is looked at before the first file is changed
for i in 0 1; do
    has="$(sed -nE "s/${before[$i]}([0-9][^\"[:space:]]*)${after[$i]}/\2/p" "${files[$i]}")"
    [[ -n "$has" ]] || fail "no version found in ${files[$i]}"
    [[ "$has" == "$from" ]] || fail "${files[$i]} has version $(echo $has), not $from"
done

tag="v$to"
[[ "$(git rev-parse --show-toplevel 2>/dev/null)" == "$(pwd -P)" ]] || fail "this is not a git checkout"
[[ "$(git symbolic-ref --short -q HEAD)" == "main" ]] || fail "the branch has to be main"
[[ -z "$(git status --porcelain)" ]] || fail "there are changes that are not committed"
git fetch --quiet origin main || fail "cannot reach origin"
[[ "$(git rev-parse HEAD)" == "$(git rev-parse FETCH_HEAD)" ]] || fail "main is not the same as on origin, pull or push first"
[[ -z "$(git tag --list "$tag")" ]] || fail "there is a tag $tag already"
there="$(git ls-remote --tags origin "refs/tags/$tag")" || fail "cannot reach origin"
[[ -z "$there" ]] || fail "there is a tag $tag on origin already"

before_it="$(git rev-parse HEAD)"
new="$(mktemp)"
undo() {
    rm -f "$new"
    [[ -n "$before_it" ]] || return 0
    git tag --delete "$tag" > /dev/null 2>&1 || true
    git reset --quiet --hard "$before_it"   # there was nothing else, see above
    echo "version-set.sh: that did not work, everything is as before" >&2
}
trap undo EXIT
for i in 0 1; do
    sed -E "s/${before[$i]}${from//./\\.}${after[$i]}/\1${to}\2/" "${files[$i]}" > "$new"
    cat "$new" > "${files[$i]}"   # keeps the mode of the file
    echo "${files[$i]}: $from -> $to"
done

git commit --quiet --message "bump $to" -- "${files[@]}"
git tag --annotate --message "$tag" "$tag"
git push --quiet --atomic origin main "refs/tags/$tag"
before_it=""
echo "pushed $tag, GitHub builds the release now"
