#!/bin/bash
# Prueba de humo del management contra un socks5d real: arranca el servidor, habla el
# protocolo por TCP y con mgmt-client, y chequea las respuestas. Correr desde la raiz
# del repo despues de `make`:   bash test/mgmt_smoke.sh
# Sale con 0 si todo esta bien. Usa bash (/dev/tcp) y curl; no necesita nc.
cd "$(dirname "$0")/.." || exit 1
SOCKS_PORT=${SOCKS_PORT:-21080}
MGMT_PORT=${MGMT_PORT:-28080}
SOCKS5D=${SOCKS5D:-./socks5d}               # SOCKS5D=./socks5d-debug para correrlo con ASan
MGMT_CLIENT=${MGMT_CLIENT:-./mgmt-client}
LOG=$(mktemp)
fails=0

rm -f access.log
"$SOCKS5D" -p "$SOCKS_PORT" -P "$MGMT_PORT" -u alice:secret -u '.dot:x' >"$LOG" 2>&1 &
PID=$!
trap 'kill -INT $PID 2>/dev/null; wait $PID 2>/dev/null; rm -f "$LOG" access.log' EXIT
sleep 1

session() {  # envia $1 (con \n escapados) al management y devuelve lo que contesta
    exec 3<>"/dev/tcp/127.0.0.1/$MGMT_PORT"
    printf "$1" >&3
    timeout 2 cat <&3
    exec 3<&-
}
check() {  # descripcion, salida, patron (grep -F -x -e)
    if printf '%s\n' "$2" | grep -Fxq -- "$3"; then echo "ok    $1"
    else echo "FALLA $1 (falta: $3)"; fails=$((fails + 1)); fi
}

out=$(session 'USERS LIST\nQUIT\n')
check "sin AUTH no se puede operar" "$out" "ERR NOT_AUTHENTICATED"

out=$(session 'AUTH admin nope\nAUTH admin admin\nUSERS LIST\nUSERS ADD bob pw\nUSERS ADD bob pw\nUSERS PASSWD ghost x\nUSERS DEL bob\nCONFIG SET idle_timeout 120\nCONFIG GET idle_timeout\nCONFIG SET connect_timeout 0\nCONFIG GET nada\nQUIT\n')
check "AUTH incorrecto"                 "$out" "ERR BAD_AUTH credenciales invalidas"
check "USERS LIST muestra a alice"      "$out" "alice"
check "USERS LIST escapa el punto"      "$out" "..dot"
check "alta duplicada"                  "$out" "ERR USER_EXISTS el usuario ya existe"
check "passwd de inexistente"           "$out" "ERR NOT_FOUND usuario inexistente"
check "CONFIG SET + GET"                "$out" "OK 120"
check "valor fuera de rango"            "$out" "ERR INVALID_ARGS valor invalido para esa clave"
check "clave inexistente"               "$out" "ERR NOT_FOUND clave de configuracion inexistente"

# los usuarios dados de alta por management son los que usa el proxy
exec 3<>"/dev/tcp/127.0.0.1/$MGMT_PORT"
printf 'AUTH admin admin\nUSERS ADD carol cpw\n' >&3; sleep 0.3
curl -s -o /dev/null --max-time 5 --socks5-hostname "carol:cpw@127.0.0.1:$SOCKS_PORT" http://localhost:9/
curl -s -o /dev/null --max-time 5 --socks5-hostname "carol:mala@127.0.0.1:$SOCKS_PORT" http://localhost:9/
# REP 0x05 (connection refused) tiene que llegar al access log, tanto con un FQDN como con una
# IP literal. Regresion: connecting.c perdia el errno del connect asincrono y respondia 0x04.
curl -s -o /dev/null --max-time 5 --socks5 "carol:cpw@127.0.0.1:$SOCKS_PORT" http://127.0.0.1:9/
sleep 0.3
alog=$(cat access.log 2>/dev/null)
check_re() {  # descripcion, salida, regex (grep -E)
    if printf '%s\n' "$2" | grep -Eq -- "$3"; then echo "ok    $1"
    else echo "FALLA $1 (falta /$3/)"; fails=$((fails + 1)); fi
}
check_re "FQDN a un puerto cerrado: rep=0x05"       "$alog" 'dest=localhost:9 .* rep=0x05$'
check_re "IP literal a un puerto cerrado: rep=0x05" "$alog" 'dest=127\.0\.0\.1:9 .* rep=0x05$'
printf 'METRICS\nQUIT\n' >&3
out=$(timeout 2 cat <&3); exec 3<&-
check "auth_ok cuenta los logins validos"  "$out" "auth_ok=2"
check "fallos_auth cuenta el invalido"   "$out" "fallos_auth=1"

# tabla llena: 64 usuarios como maximo
out=$({ printf 'AUTH admin admin\n'; for i in $(seq 1 70); do printf 'USERS ADD u%d p\n' "$i"; done; printf 'QUIT\n'; } \
      | { exec 3<>"/dev/tcp/127.0.0.1/$MGMT_PORT"; cat >&3; timeout 2 cat <&3; })
check "USERS_FULL al pasar de 64" "$out" "ERR USERS_FULL se alcanzo el maximo de usuarios"

out=$("$MGMT_CLIENT" -P "$MGMT_PORT" -u admin -p admin users list 2>/dev/null)
check "mgmt-client quita el punto de escape" "$out" ".dot"

[ $fails -eq 0 ] && echo "mgmt_smoke: todo bien" || echo "mgmt_smoke: $fails fallas"
exit $((fails > 0))
