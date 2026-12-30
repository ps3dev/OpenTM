#!/usr/bin/env bash
# Makes a new version of OpenTM, which GitHub then builds and releases:
#
#   packaging/version-set.sh <from> <to>
#
# Changes the version everywhere it is written down, commits that, tags it as
# v<to>, and pushes both to main, after asking. If the push is refused,
# everything is as before.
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
web="$(git remote get-url origin | sed -nE 's#^(https://|ssh://git@|git@)github\.com[:/](.*)$#https://github.com/\2#p')"
web="${web%.git}"
echo "This makes version $to out of $from, from $(git log -1 --format='%h "%s"')."
echo "GitHub builds and publishes the release right away. Has the last build of main passed?"
[[ -z "$web" ]] || echo "  $web/commit/$before_it/checks"
printf 'Push %s to main? [y/N] ' "$tag"
answer=""
read -r answer || echo
case "$answer" in
    y|Y|yes|Yes|YES) ;;
    *) fail "nothing was changed" ;;
esac
# undoing would take along what was changed while the question was open
[[ -z "$(git status --porcelain)" && "$(git symbolic-ref --short -q HEAD) $(git rev-parse HEAD)" == "main $before_it" ]] || fail "the checkout has changed meanwhile, nothing was done"

new="$(mktemp)"
pushing=""
undo() {
    rm -f "$new"
    [[ -n "$before_it" ]] || return 0
    # the push can have arrived although its answer did not
    if [[ -n "$pushing" ]]; then
        local there ours
        ours="$(git rev-parse "refs/tags/$tag")"
        if ! there="$(git ls-remote --tags origin "refs/tags/$tag")"; then
            cat >&2 <<END
version-set.sh: the push failed, and origin cannot be reached to see whether it
arrived. If it did, GitHub is building the release. The commit and the tag are
kept here. To see whether the tag is there:
  git ls-remote --tags origin $tag
If it is, all is done. If not, push again, or undo it here:
  git push --atomic origin main refs/tags/$tag
  git tag --delete $tag && git reset --hard $before_it
END
            return 0
        fi
        if [[ "${there%%[[:space:]]*}" == "$ours" ]]; then
            echo "version-set.sh: the push reported an error, but $tag is on origin, so GitHub builds the release now" >&2
            return 0
        fi
    fi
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
pushing=1
git push --quiet --atomic origin main "refs/tags/$tag"
before_it=""
echo "pushed $tag, GitHub builds the release now"
