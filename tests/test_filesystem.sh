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
expect_line 'inode=1 tipo=directorio tamano=128 bloques=1 propietario=0 modo=0755' "$setup"
expect_line 'inode=0 tipo=directorio tamano=96 bloques=1 propietario=0 modo=0755' "$setup"
expect_line 'proyectos/' "$setup"
expect_absent 'sin_sesion/' "$setup"
expect_absent 'Filesystem: directorio no accesible' "$setup"

student="$(run_shell 'fs_login estudiante clave' \
  'fs_cat proyectos/entrega4.txt' 'fs_write proyectos/entrega4.txt otro' \
  'fs_cat /proyectos/privado/datos' 'fs_ls /proyectos/privado' \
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
expect_absent 'sistema de archivos' "$student"
expect_absent 'secreto' "$student"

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
  'fs_stat limite' "fs_write limite $medium" 'fs_stat limite')"
expect_line 'Filesystem: no hay bloques libres' "$capacity"
expect_line 'inode=55 tipo=archivo tamano=0 bloques=0 propietario=0 modo=0644' "$capacity"
expect_line 'inode=55 tipo=archivo tamano=760 bloques=3 propietario=0 modo=0644' "$capacity"

echo "[OK] Persistencia, rutas, autenticacion, permisos y reutilizacion de bloques"
