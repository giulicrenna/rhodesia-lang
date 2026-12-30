#!/bin/bash
# Compara Rhodesia VM (default, sin --eval) vs Python en cada caso de banco
# de pruebas de bench/*.rho que tenga un bench/*.py gemelo.
# Alterna N pasadas de cada uno e informa la mediana y el rango intercuartil
# (IQR); si los rangos se solapan el caso queda como "tie". Se detiene si un
# programa termina con error.
# Usage: [BENCH_RUNS=15] run.sh [rhodesia_binary] [python]
set -u
cd "$(dirname "$0")"

RH=${1:-}
if [ -z "$RH" ]; then
    for cand in "../build/rhodesia" "./rhodesia" "/usr/local/bin/rhodesia"; do
        if [ -x "$cand" ]; then RH="$cand"; break; fi
    done
fi
if [ -z "$RH" ]; then
    echo "rhodesia binary not found. Pass path as arg 1 (or build it)." >&2
    exit 1
fi

PY=${2:-python3}
if ! command -v "$PY" >/dev/null 2>&1; then PY=python; fi
if ! command -v "$PY" >/dev/null 2>&1; then
    echo "python not found. Pass path as arg 2." >&2
    exit 1
fi

RUNS=${BENCH_RUNS:-15}

# wall-clock milliseconds of one run
ms() {
    local s e err
    s=$(date +%s%N)
    if ! err=$("$@" 2>&1 >/dev/null); then
        printf 'failed: %s\n%s\n' "$*" "$err" >&2
        return 1
    fi
    e=$(date +%s%N)
    echo $(( (e - s) / 1000000 ))
}

# "q1 median q3" in seconds from times in ms, interpolating linearly
spread() {
    printf '%s\n' "$@" | sort -n | awk '
        { t[NR] = $1 / 1000 }
        function at(p,    h, i, j) {
            h = (NR - 1) * p + 1; i = int(h); j = i < NR ? i + 1 : i
            return t[i] + (h - i) * (t[j] - t[i])
        }
        END { printf "%.3f %.3f %.3f", at(0.25), at(0.5), at(0.75) }'
}

row='%-12s %11s %7s %11s %7s %9s %s\n'
printf "$row" "case" "rhodesia_vm" "iqr" "python" "iqr" "abs_diff" "winner"
printf "$row" "----" "-----------" "---" "------" "---" "--------" "------"

for rho in *.rho; do
    [ -f "$rho" ] || continue
    name=${rho%.rho}
    [ -f "$name.py" ] || continue

    # alternated, so a change in machine load reaches both sides
    vm_times=(); py_times=()
    for _ in $(seq "$RUNS"); do
        t=$(ms "$RH" "$rho") || exit 1
        vm_times+=("$t")
        t=$(ms "$PY" "$name.py") || exit 1
        py_times+=("$t")
    done
    read -r v1 vmed v3 <<< "$(spread "${vm_times[@]}")"
    read -r p1 pmed p3 <<< "$(spread "${py_times[@]}")"

    read -r viqr piqr diff winner <<< "$(awk -v v1="$v1" -v vm="$vmed" -v v3="$v3" \
        -v p1="$p1" -v pm="$pmed" -v p3="$p3" 'BEGIN{
        d = vm - pm
        w = (v1 <= p3 && p1 <= v3) ? "tie" : (d < 0 ? "Rhodesia VM" : "Python")
        printf "%.3f %.3f %.3f %s", v3 - v1, p3 - p1, d < 0 ? -d : d, w
    }')"
    printf "$row" "$name" "$vmed" "$viqr" "$pmed" "$piqr" "$diff" "$winner"
done
