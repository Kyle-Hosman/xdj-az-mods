# SPDX-License-Identifier: GPL-3.0-only
# Cases for the part of azrs.sh that sends a track's audio. run.sh puts W (a scratch folder)
# and that part of the script above this file. The app is a curl function that keeps what was
# sent. Like curl, it reads [ ] { } in the name after -T as a set of files unless -g is given,
# and then finds no such file. Where curl is installed, the same names go through it too.
D=$W/d; LOG=$W/log; SRC=$W/src
mkdir -p $D "$SRC"
az(){ echo "X-Test: $2 $3 $4"; }
bad=0
fail(){ echo "FAIL  azrs put: $1"; bad=1; }
curl(){
    local g= up= out= url= hdr=
    while [ $# -gt 0 ]; do
        case "$1" in
            -g) g=1 ;;
            -T) up=$2; shift ;;
            -o) out=$2; shift ;;
            -H) hdr=$2; shift ;;
            -m|-w|--speed-limit|--speed-time) shift ;;
            -sS) ;;
            *) url=$1 ;;
        esac
        shift
    done
    if [ -z "$g" ]; then
        case "$up" in *'['*|*']'*|*'{'*|*'}'*) echo "curl: (3) bad range in URL" >&2; return 3 ;; esac
    fi
    [ -f $W/down ] && { printf 000; return 7; }
    cp "$up" $W/got || return 26
    echo "$hdr" > $W/hdr; echo "$url" > $W/url
    echo '{"state": "queued"}' > "$out"
    printf 200
}
sends(){   # $1 what  $2 file name: sent whole, as the request the app expects
    printf 'audio of %s' "$2" > "$SRC/$2"
    rm -f $W/got $W/hdr $W/url
    code=$(put_audio 10.0.0.9:8766 app1 j1 "$SRC/$2")
    [ "$code" = 200 ] || { fail "$1: the answer was '$code'"; return; }
    cmp -s "$SRC/$2" $W/got || fail "$1: the bytes sent are not the file's"
    [ "$(cat $W/url)" = "http://10.0.0.9:8766/v1/jobs/j1/audio" ] || fail "$1: sent to $(cat $W/url)"
    [ "$(cat $W/hdr)" = "X-Test: PUT /v1/jobs/j1/audio $(wc -c < "$SRC/$2" | tr -d ' ')" ] || fail "$1: signed as '$(cat $W/hdr)'"
}
sends "a plain name" "Track.flac"
sends "square brackets in the name" "A - B [Prod. by C].flac"
sends "braces in the name" "A {x,y} B.mp3"
sends "a range in the name" "Mix [1-3].wav"

# ---- no answer: the code says so, and the answer of an earlier upload is not left behind
[ -s $D/put.out ] || fail "the app's answer was not kept"
: > $W/down
code=$(put_audio 10.0.0.9:8766 app1 j2 "$SRC/Track.flac")
[ "$code" = 000 ] || fail "no answer: the code was '$code'"
[ -e $D/put.out ] && fail "no answer: the answer of the upload before is still there"
rm -f $W/down

# ---- curl itself, where it is installed: the stand-in's rule is curl's
if env curl --version >/dev/null 2>&1; then
    for n in "A - B [Prod. by C].flac" "A {x,y} B.mp3"; do
        env curl -sS -m 3 -T "$SRC/$n" -o /dev/null http://127.0.0.1:1/x 2>/dev/null
        case $? in 3|26) ;; *) fail "curl without -g took '$n' as one file: the stand-in is wrong" ;; esac
        env curl -sS -g -m 3 -T "$SRC/$n" -o /dev/null http://127.0.0.1:1/x 2>/dev/null
        case $? in 3|26) fail "curl -g did not take '$n' as one file" ;; esac
    done
else
    echo "(azrs put: curl is not installed here, the stand-in only)"
fi
exit $bad
