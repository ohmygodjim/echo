#!/bin/bash
# Renaming finished films, for real, on an exFAT image: the engine downloads,
# the helper renames with no window open, and renames cut short by a crash or
# a pulled drive are finished. Run bin/build first. Uses sudo, python3, ffmpeg.
set -uo pipefail
sudo() { command sudo -n "$@"; } # never a prompt
. "$(dirname "$0")/netns.sh"
. "$(dirname "$0")/drive.sh"
refuse_real "$UNIT" "$CONFIG" "$SOCK" || exit 1
helper=""
stop_helper() { [[ -z $helper ]] || { kill "$(cat "$W/helper.pid")" 2>/dev/null; wait "$helper" 2>/dev/null; helper=""; }; }
start_helper() { in_ns "$W/helper.pid" "$APP" prepare >>"$W/helper.log" 2>&1 & helper=$!; sleep 1; }
remove_all() { stop_helper; tear_down; }
trap remove_all EXIT

set_up
start_daemon || { echo "no daemon"; exit 1; }
STATE="$CONFIG/names.json"

# film PATH LABEL: a feature-length video, small enough to seed in a moment.
film() {
  mkdir -p "$(dirname "$1")"
  ffmpeg -v error -y -f lavfi -i color=c=black:s=1920x800:r=1/10 -t 3100 -pix_fmt yuv420p \
    -c:v libx264 -preset ultrafast -metadata "title=$2" "$1"
}
# made NAME: the torrent of $SRC/NAME, added and downloaded to the end.
made() {
  python3 -I "$PEER" make "$SRC/$1" >/dev/null
  rpc torrent_add "{\"metainfo\":\"$(base64 -w0 "$SRC/$1.torrent")\"}" >/dev/null
  seed "$1"
}
get() { # NAME: downloads it, and sets H
  made "$1"; H=$(hash_of "$1")
  check "$1: downloaded" until_true 120 is "$H" status 6
  stop_seeders
}
# state PYTHON-EXPRESSION over s, the helper's notes
state() {
  python3 -I -c 'import json,sys
s=json.load(open(sys.argv[1])); print(eval(sys.argv[2]))' "$STATE" "$1" 2>/dev/null
}
note() { state "s['torrents'].get('$1',{}).get('$2','')"; }
noted() { [[ $(note "$1" state) == "$2" ]]; }
# edit PYTHON-STATEMENT changing s, as the window would
edit() {
  python3 -I -c 'import json,os,sys
p=sys.argv[1]; s=json.load(open(p)); exec(sys.argv[2]); json.dump(s,open(p+".t","w")); os.replace(p+".t",p)' "$STATE" "$1"
}
name_is() { is "$1" name "\"$2\""; }
folder_is() { is "$1" download_dir "\"$2\""; }
healthy() { # HASH: seeding, no error, and every piece checks out on disk
  is "$1" error 0 || return 1
  rpc torrent_verify "{\"ids\":[\"$1\"]}" >/dev/null
  sleep 1
  until_true 30 is "$1" status 6 && is "$1" percent_done 1.0 && is "$1" error 0
}

echo "0. What finished before the helper first ran stays as it is"
film "$SRC/Old.Film.2001.1080p/old.mkv" old
get Old.Film.2001.1080p; OLD=$H
sleep 2
start_helper
check "the first look is written down" until_true 30 test -s "$STATE"
sleep 3
check "left alone" name_is "$OLD" Old.Film.2001.1080p

echo "1. A folder, with no window open"
F=The.Paper.Lighthouse.2019.2160p.WEB.x265-GRP
T1="The Paper Lighthouse (2019) (1080p)"
film "$SRC/$F/movie.mkv" lighthouse
echo "subtitles" >"$SRC/$F/movie.srt"
get "$F"; LIGHT=$H
check "renamed" until_true 60 name_is "$LIGHT" "$T1"
check "on the drive" test -f "$DL/$T1/movie.mkv" -a -f "$DL/$T1/movie.srt" -a ! -e "$DL/$F"
check "noted" until_true 10 noted "$LIGHT" renamed
check "still seeding, every piece there" healthy "$LIGHT"
check "no window was open" test ! -e "$W/window.pid"
stop_daemon; start_daemon
check "the engine kept the name" name_is "$LIGHT" "$T1"
check "and still seeds it" until_true 30 healthy "$LIGHT"

echo "2. A single file gets a folder, without a copy"
S=Lone.Film.2001.1080p.mp4
T2="Lone Film (2001) (1080p)"
stop_helper
film "$SRC/$S" lone
get "$S"; LONE=$H
inode=$(stat -c %i "$DL/$S")
start_helper
check "moved into its folder" until_true 60 folder_is "$LONE" "$DL/$T2"
check "same name inside, the same file" test "$(stat -c %i "$DL/$T2/$S" 2>/dev/null)" = "$inode" -a ! -e "$DL/$S"
check "still seeding" healthy "$LONE"

echo "3. A name that is taken: left, said, not tried again"
mkdir -p "$DL/CLASH FILM (2005) (1080p)"; echo theirs >"$DL/CLASH FILM (2005) (1080p)/mine"
film "$SRC/Clash.Film.2005.1080p/c.mkv" clash
get Clash.Film.2005.1080p; CLASH=$H
check "offered, not renamed" until_true 60 noted "$CLASH" offer
check "reason" test "$(note "$CLASH" reason)" = clash
check "both as they were" test -f "$DL/Clash.Film.2005.1080p/c.mkv" -a "$(cat "$DL/CLASH FILM (2005) (1080p)/mine")" = theirs
stamp=$(stat -c %y "$STATE"); sleep 4
check "and left in peace" test "$(stat -c %y "$STATE")" = "$stamp"

echo "4. Undo, for a folder and for a single file"
now=$(date +%s%3N)
edit "s['requests']=[{'id':$now,'action':'undo','hash':'$LIGHT','name':''},{'id':$now+1,'action':'undo','hash':'$LONE','name':''}]"
check "the folder's name is back" until_true 60 name_is "$LIGHT" "$F"
check "on the drive" test -f "$DL/$F/movie.mkv" -a ! -e "$DL/$T1"
check "the single file is back" until_true 60 folder_is "$LONE" "$DL"
check "its folder is gone" test -f "$DL/$S" -a ! -e "$DL/$T2"
answered() { [[ $(state "sorted(a['ok'] for a in s['answers'])") == "[True, True]" ]]; }
check "both answered" until_true 10 answered
sleep 4
check "never again by itself" name_is "$LIGHT" "$F"
check "both seed" eval 'healthy "$LIGHT" && healthy "$LONE"'

echo "5. Switched off"
edit "s['enabled']=False"
film "$SRC/Off.Film.2012.1080p/o.mkv" off
get Off.Film.2012.1080p; OFF=$H
sleep 5
check "left alone" name_is "$OFF" Off.Film.2012.1080p
edit "s['enabled']=True; import time; s['since']=int(time.time())+1"
sleep 4
check "and stays so when on again" name_is "$OFF" Off.Film.2012.1080p

# journal HASH FROM TO SINGLE: what the helper writes before it renames
journal() {
  edit "s['journal']={'hash':'$1','parent':'$DL','from':'$2','to':'$3','single':$4,'undo':False,'restart':False,'manual':False}"
}
# waiting NAME: a finished torrent the helper hasn't got to yet
waiting() {
  stop_helper
  film "$SRC/$1" "$1"
  get "${1%%/*}"
}

echo "6. A crash halfway: the disk renamed, the engine not told"
waiting Crash.Film.2010.1080p/c.mkv; CRASH=$H
journal "$CRASH" Crash.Film.2010.1080p "Crash Film (2010) (1080p)" False
mv "$DL/Crash.Film.2010.1080p" "$DL/Crash Film (2010) (1080p)"
start_helper
check "finished" until_true 60 name_is "$CRASH" "Crash Film (2010) (1080p)"
check "noted" until_true 30 noted "$CRASH" renamed
check "seeding" healthy "$CRASH"

echo "7. A crash halfway: the engine told, the disk not"
waiting Half.Film.2011.1080p/h.mkv; HALF=$H
journal "$HALF" Half.Film.2011.1080p "Half Film (2011) (1080p)" False
# As when the disk refuses: the engine takes the new name all the same.
mv "$DL/Half.Film.2011.1080p" "$W/aside"
rpc torrent_rename_path "{\"ids\":[\"$HALF\"],\"path\":\"Half.Film.2011.1080p\",\"name\":\"Half Film (2011) (1080p)\"}" >/dev/null
check "the engine has it" until_true 20 name_is "$HALF" "Half Film (2011) (1080p)"
mv "$W/aside" "$DL/Half.Film.2011.1080p"
start_helper
check "rolled back and done again" until_true 90 test -f "$DL/Half Film (2011) (1080p)/h.mkv"
check "engine and disk agree" until_true 30 name_is "$HALF" "Half Film (2011) (1080p)"
check "seeding" healthy "$HALF"

echo "8. A single file cut short between the two folders"
waiting Cut.Film.2013.1080p.mp4; CUT=$H
journal "$CUT" Cut.Film.2013.1080p.mp4 "Cut Film (2013) (1080p)" True
mkdir "$DL/Cut Film (2013) (1080p)"; mv "$DL/Cut.Film.2013.1080p.mp4" "$DL/Cut Film (2013) (1080p)/"
start_helper
check "finished" until_true 60 folder_is "$CUT" "$DL/Cut Film (2013) (1080p)"
check "noted" until_true 30 noted "$CUT" renamed
check "seeding" healthy "$CUT"

echo "9. The drive pulled halfway"
waiting Pulled.Film.2014.1080p/p.mkv; PULLED=$H
journal "$PULLED" Pulled.Film.2014.1080p "Pulled Film (2014) (1080p)" False
mv "$DL/Pulled.Film.2014.1080p" "$DL/Pulled Film (2014) (1080p)"
rpc torrent_stop "{\"ids\":[\"$PULLED\"]}" >/dev/null; sleep 1
stop_daemon; sudo umount "$MNT"; start_daemon
start_helper
sleep 5
check "nothing written where the drive was" test -z "$(ls -A "$MNT")"
check "the rename is still to do" test "$(state "s['journal']['hash']")" = "$PULLED"
mount_drive
check "finished once it is back" until_true 90 name_is "$PULLED" "Pulled Film (2014) (1080p)"
check "noted" until_true 30 noted "$PULLED" renamed
check "paused, as it was" is "$PULLED" status 0

echo "10. ffprobe shut in, from a unit like the helper's, on the drive"
# The helper's own [Service] lines, as properties of a user unit.
props=()
while IFS= read -r line; do props+=(-p "$line"); done < <(sed -n '/^\[Service\]/,/^\[Install\]/p' \
  "$REPO/share/echo-torrent-prepare.service.in" | grep -E '^[A-Za-z]+=' | grep -vE '^(ExecStart|Restart|RestartSec)=')
film "$DL/Probed From A Unit (2010)/p.mkv" probed
sync
check "probed" systemd-run --user --wait --pipe --quiet --collect "${props[@]}" \
  -E QT_QPA_PLATFORM=offscreen -E "ECHO_TEST_FILM=$DL/Probed From A Unit (2010)/p.mkv" \
  "$REPO/build/names_tests" probesTheFilmAskedFor -o "$W/probe.txt,txt"
check "and really looked at" grep -q "^PASS *: NamesTests::probesTheFilmAskedFor" "$W/probe.txt"

echo "failures: $failures"
exit $((failures > 0))
