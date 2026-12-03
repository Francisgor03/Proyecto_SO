#!/usr/bin/env bash
set -euo pipefail

shell_bin="${1:?uso: test_filesystem.sh <shell>}"
shell_bin="$(cd -- "$(dirname -- "$shell_bin")" && pwd)/$(basename -- "$shell_bin")"
test_dir="$(mktemp -d)"
trap 'rm -rf -- "$test_dir"' EXIT
cd -- "$test_dir"

run_shell() {
  local output
  output="$(printf '%s\n' "$@" 'exit' | "$shell_bin" 2>&1)" || return
  printf '%s\n' "${output//coreos\$ /}"
}

expect_line() {
  if ! grep -Fxq -- "$1" <<<"$2"; then
    printf 'Falta la linea esperada: %s\nSalida:\n%s\n' "$1" "$2" >&2
    exit 1
  fi
}

expect_absent() {
  if grep -Fxq -- "$1" <<<"$2"; then
    printf 'Linea inesperada: %s\nSalida:\n%s\n' "$1" "$2" >&2
    exit 1
  fi
}

bitmap() {
  dd if=disco_virtual.bin bs=256 skip=5 count=1 2>/dev/null
}

run_shell >/dev/null
bitmap > bitmap-inicial

setup="$(run_shell \
  'fs_whoami' 'fs_mkdir sin_sesion' \
  'fs_login admin incorrecta' 'fs_whoami' 'fs_login admin admin' \
  'fs_adduser estudiante clave' 'fs_adduser estudiante duplicada' \
  'fs_mkdir proyectos' 'fs_mkdir proyectos/privado' \
  'fs_touch proyectos/entrega4.txt' \
  'fs_write proyectos/entrega4.txt sistema de archivos' \
  'fs_touch proyectos/privado/datos' 'fs_write proyectos/privado/datos secreto' \
  'fs_chmod proyectos/privado 0744' 'fs_chmod proyectos/entrega4.txt 0600' \
  'fs_cat' 'fs_write' 'fs_write proyectos/entrega4.txt' \
  'fs_cd /proyectos/privado' 'fs_cd ..' 'fs_stat .' \
  'fs_cd ..' 'fs_cd ..' 'fs_stat .' 'fs_ls /')"
expect_line 'Sin sesion' "$setup"
expect_line 'Filesystem: inicie sesion con fs_login' "$setup"
expect_line 'Filesystem: credenciales invalidas' "$setup"
expect_line 'Filesystem: el usuario ya existe' "$setup"
expect_line 'Uso: fs_cat <ruta>' "$setup"
expect_line 'Uso: fs_write <ruta> <texto>' "$setup"
expect_line 'Directorio creado: proyectos' "$setup"
expect_line 'Archivo vacio creado: proyectos/entrega4.txt' "$setup"
expect_line 'Archivo escrito: proyectos/entrega4.txt (19 bytes, 1 bloque de datos)' "$setup"
expect_line 'Permisos actualizados: proyectos/entrega4.txt (modo 0600)' "$setup"
expect_line 'Directorio seleccionado: /proyectos/privado (i-nodo 2)' "$setup"
expect_line 'Directorio seleccionado: .. (i-nodo 0)' "$setup"
expect_line 'inode=1 tipo=directorio tamano=128 bloques=1 propietario=0 modo=0755' "$setup"
expect_line 'inode=0 tipo=directorio tamano=96 bloques=1 propietario=0 modo=0755' "$setup"
expect_line 'proyectos/' "$setup"
expect_absent 'sin_sesion/' "$setup"
expect_absent 'Directorio creado: sin_sesion' "$setup"
expect_absent 'Filesystem: directorio no accesible' "$setup"

student="$(run_shell 'fs_login estudiante clave' \
  'fs_cat proyectos/entrega4.txt' 'fs_write proyectos/entrega4.txt otro' \
  'fs_cat /proyectos/privado/datos' 'fs_ls -l /proyectos/privado' \
  'fs_cd /proyectos/privado' 'fs_stat /proyectos/privado/datos' \
  'fs_mkdir /proyectos/estudiante' 'fs_rm /proyectos/entrega4.txt' \
  'fs_adduser otro clave' 'fs_mount disco_virtual.bin' 'fs_whoami' \
  'fs_cat proyectos/entrega4.txt')"
expect_line 'Sesion iniciada: estudiante' "$student"
expect_line "Filesystem: no se puede leer 'proyectos/entrega4.txt'" "$student"
expect_line "Filesystem: no se puede escribir 'proyectos/entrega4.txt'" "$student"
expect_line "Filesystem: no se puede leer '/proyectos/privado/datos'" "$student"
expect_line 'Filesystem: no se puede listar' "$student"
expect_line 'Filesystem: directorio no accesible' "$student"
expect_line 'Filesystem: ruta no encontrada' "$student"
expect_line "Filesystem: no se puede crear '/proyectos/estudiante'" "$student"
expect_line "Filesystem: no se puede eliminar '/proyectos/entrega4.txt'" "$student"
expect_line 'Filesystem: solo admin puede crear usuarios' "$student"
expect_line 'Sin sesion' "$student"
expect_line 'Filesystem: inicie sesion con fs_login' "$student"
expect_line 'Filesystem montado: disco_virtual.bin (inicie sesion con fs_login)' "$student"
expect_absent 'Archivo escrito: proyectos/entrega4.txt (4 bytes, 1 bloque de datos)' "$student"
expect_absent 'Directorio seleccionado: /proyectos/privado (i-nodo 2)' "$student"
expect_absent 'Entrada eliminada: /proyectos/entrega4.txt' "$student"
expect_absent 'sistema de archivos' "$student"
expect_absent 'secreto' "$student"
expect_absent 'INO PERMISOS   MODO DUENO                     GID  BYTES BLQ MODIFICADO (UTC)    NOMBRE' "$student"

touch invalido.bin
cleanup="$(run_shell 'fs_login admin admin' 'fs_mount invalido.bin' \
  'fs_stat proyectos/entrega4.txt' 'fs_cat proyectos/entrega4.txt' \
  'fs_rm proyectos' 'fs_rm proyectos/privado/datos' \
  'fs_cd proyectos/privado' 'fs_rm /proyectos/privado' 'fs_cd ..' \
  'fs_rm privado' 'fs_rm entrega4.txt' 'fs_cd ..' 'fs_rm proyectos' \
  'fs_ls /' 'fs_umount' 'fs_ls /')"
expect_line 'Filesystem: contenedor invalido o incompatible' "$cleanup"
expect_line 'inode=3 tipo=archivo tamano=19 bloques=1 propietario=0 modo=0600' "$cleanup"
expect_line 'sistema de archivos' "$cleanup"
expect_line 'Filesystem: directorio no vacio' "$cleanup"
expect_line 'Filesystem: no se puede eliminar el directorio actual' "$cleanup"
expect_line 'Filesystem: no hay un disco montado' "$cleanup"
expect_line 'Entrada eliminada: entrega4.txt' "$cleanup"
expect_line 'Directorio vacio: /' "$cleanup"
expect_absent 'Filesystem montado: invalido.bin (inicie sesion con fs_login)' "$cleanup"
expect_absent 'proyectos/' "$cleanup"
test ! -s invalido.bin
bitmap > bitmap-final
cmp bitmap-inicial bitmap-final

printf -v large '%0990d' 0
printf -v medium '%0760d' 0
commands=('fs_mount capacidad.bin' 'fs_login admin admin')
for ((i=0; i<54; i++)); do
  commands+=("fs_touch f$i" "fs_write f$i $large")
done
capacity="$(run_shell "${commands[@]}" 'fs_touch limite' "fs_write limite $large" \
  'fs_stat limite' "fs_write limite $medium" 'fs_stat limite' 'fs_check')"
expect_line 'Filesystem: no hay bloques libres' "$capacity"
expect_line 'inode=55 tipo=archivo tamano=0 bloques=0 propietario=0 modo=0644' "$capacity"
expect_line 'inode=55 tipo=archivo tamano=760 bloques=3 propietario=0 modo=0644' "$capacity"
expect_line 'fs_check: asignacion de bloques consistente' "$capacity"

usage="$(run_shell 'fs_mount espacio.bin' 'fs_df' 'fs_check' \
  'fs_login admin admin' 'fs_df extra' 'fs_check extra' \
  'fs_df' 'fs_touch ejemplo' 'fs_df' 'fs_write ejemplo Hola' 'fs_df' \
  'fs_check' 'fs_rm ejemplo' 'fs_df' 'fs_umount' 'fs_check' \
  'fs_mount espacio.bin' 'fs_login admin admin' 'fs_df' 'fs_check')"
expect_line 'Filesystem: inicie sesion con fs_login' "$usage"
expect_line 'Filesystem: no hay un disco montado' "$usage"
expect_line 'Uso: fs_df' "$usage"
expect_line 'Uso: fs_check' "$usage"
expect_line 'fs_check: asignacion de bloques consistente' "$usage"
grep -E '^(Bloques de datos |I-nodos:)' <<<"$usage" > espacio-observado
cat > espacio-esperado <<'EOF'
Bloques de datos (256 bytes): total=227 usados=1 libres=226
I-nodos: total=64 usados=1 libres=63
Bloques de datos (256 bytes): total=227 usados=1 libres=226
I-nodos: total=64 usados=2 libres=62
Bloques de datos (256 bytes): total=227 usados=2 libres=225
I-nodos: total=64 usados=2 libres=62
Bloques de datos (256 bytes): total=227 usados=1 libres=226
I-nodos: total=64 usados=1 libres=63
Bloques de datos (256 bytes): total=227 usados=1 libres=226
I-nodos: total=64 usados=1 libres=63
EOF
diff -u espacio-esperado espacio-observado

visual="$(run_shell 'fs_mount visual.bin' 'fs_login admin admin' 'fs_mapa extra' \
  'fs_touch ejemplo' 'fs_mapa' 'fs_write ejemplo Hola' 'fs_chmod ejemplo 0600' \
  'fs_mapa' 'fs_ls -l' 'fs_ls /' 'fs_rm ejemplo' 'fs_mapa' 'fs_ls -l /')"
expect_line 'Uso: fs_mapa' "$visual"
expect_line 'ejemplo' "$visual"
expect_line 'Directorio vacio: /' "$visual"
grep -Eq '^ *1 +-rw------- +0600 +admin +0 +4 +1 +[0-9-]+ [0-9:]+ +ejemplo$' <<<"$visual"
map_rows="$(awk '$1 == "016:" {print $15, $16}' <<<"$visual")"
test "$map_rows" = $'00 .\n00 01\n00 .'

# Usar una imagen desechable con archivos que ocupan los bloques 30 y 31.
run_shell 'fs_mount diagnostico.bin' 'fs_login admin admin' \
  'fs_touch uno' 'fs_write uno Hola' 'fs_touch dos' 'fs_write dos Hola' >/dev/null
cp diagnostico.bin puntero-invalido.bin

# El byte 3 del mapa representa los bloques 24 a 31. 0xbe libera 24 y 30.
printf '\276' | dd of=diagnostico.bin bs=1 seek=$((5 * 256 + 3)) conv=notrunc status=none
# Copiar el primer puntero directo del i-nodo 1 al del i-nodo 2.
dd if=diagnostico.bin bs=1 skip=$((6 * 256 + 80 + 48)) count=4 status=none |
  dd of=diagnostico.bin bs=1 seek=$((6 * 256 + 2 * 80 + 48)) conv=notrunc status=none
cp diagnostico.bin antes.bin
diagnostic="$(run_shell 'fs_mount diagnostico.bin' 'fs_login admin admin' 'fs_check' 'fs_mapa')"
expect_line 'fs_check: bloque 30 con referencia duplicada (i-nodos 1 y 2)' "$diagnostic"
expect_line 'fs_check: bloque reservado 24 marcado libre' "$diagnostic"
expect_line 'fs_check: bloque 30 referenciado por i-nodo 1 pero marcado libre' "$diagnostic"
expect_line 'fs_check: bloque 31 marcado ocupado sin referencia' "$diagnostic"
expect_line 'fs_check: inconsistencias detectadas=4' "$diagnostic"
expect_absent 'fs_check: asignacion de bloques consistente' "$diagnostic"
test "$(awk '$1 == "016:" {print $10, $16, $17}' <<<"$diagnostic")" = '! ! !'
cmp antes.bin diagnostico.bin

# Asignar un bloque reservado al archivo y simular una cantidad fuera de rango.
printf '\000\000\000\000' |
  dd of=puntero-invalido.bin bs=1 seek=$((6 * 256 + 80 + 48)) conv=notrunc status=none
printf '\011' |
  dd of=puntero-invalido.bin bs=1 seek=$((6 * 256 + 80 + 24)) conv=notrunc status=none
invalid="$(run_shell 'fs_mount puntero-invalido.bin' 'fs_login admin admin' 'fs_check')"
expect_line 'fs_check: i-nodo 1 con tamano o cantidad de bloques incoherente' "$invalid"
expect_line 'fs_check: i-nodo 1 referencia el bloque invalido 0' "$invalid"
expect_absent 'fs_check: asignacion de bloques consistente' "$invalid"

run_shell 'fs_mount reinicio.bin' 'fs_login admin admin' \
  'fs_adduser estudiante clave' 'fs_mkdir demo' 'fs_touch demo/hola' \
  'fs_write demo/hola Entrega 4' >/dev/null
cp reinicio.bin original-reinicio
denied="$(run_shell 'fs_mount reinicio.bin' 'fs_login estudiante clave' \
  'fs_reset reinicio.bin' 'fs_login admin admin' 'fs_reset' 'fs_reset disco_virtual.bin')"
expect_line 'fs_reset: solo admin puede reiniciar el disco' "$denied"
expect_line 'Uso: fs_reset <contenedor_montado>' "$denied"
expect_line 'fs_reset: indique la ruta del disco montado' "$denied"
cmp original-reinicio reinicio.bin
test ! -e reinicio.bin.bak.*

reset="$(run_shell 'fs_mount reinicio.bin' 'fs_login admin admin' 'fs_reset reinicio.bin' \
  'fs_whoami' 'fs_mount reinicio.bin' 'fs_login estudiante clave' 'fs_login admin admin' 'fs_ls /' 'fs_check' \
  'fs_adduser estudiante clave' 'fs_mkdir demo' 'fs_touch demo/hola')"
expect_line 'Disco reiniciado: reinicio.bin (inicie sesion con fs_login)' "$reset"
test "$(grep -Fxc 'Filesystem montado: reinicio.bin (inicie sesion con fs_login)' <<<"$reset")" -eq 2
expect_line 'Sin sesion' "$reset"
expect_line 'Filesystem: credenciales invalidas' "$reset"
expect_line 'Directorio vacio: /' "$reset"
expect_line 'fs_check: asignacion de bloques consistente' "$reset"
expect_line 'Usuario creado: estudiante' "$reset"
expect_line 'Directorio creado: demo' "$reset"
expect_line 'Archivo vacio creado: demo/hola' "$reset"
backups=(reinicio.bin.bak.*)
test "${#backups[@]}" -eq 1
cmp original-reinicio "${backups[0]}"
restored="$(run_shell "fs_mount ${backups[0]}" 'fs_login admin admin' 'fs_cat demo/hola')"
expect_line 'Entrega 4' "$restored"

echo "[OK] Persistencia, rutas, autenticacion, permisos, listado, mapa, diagnostico y reinicio"
