#!/usr/bin/env bash
set -euo pipefail

shell_bin="${1:?uso: test_filesystem.sh <shell>}"
rm -f disco_virtual.bin

first_run="$(
  printf '%s\n' \
    'fs_mkdir proyectos' \
    'fs_touch proyectos/entrega4.txt' \
    'fs_write proyectos/entrega4.txt sistema de archivos' \
    'fs_stat proyectos/entrega4.txt' \
    'fs_adduser estudiante clave' \
    'fs_chmod proyectos/entrega4.txt 0600' \
    'fs_stat proyectos/entrega4.txt' \
    'exit' | "$shell_bin" 2>&1
)"
grep -q 'tipo=archivo' <<<"$first_run"
grep -q 'modo=0600' <<<"$first_run"

second_run="$(
  printf '%s\n' \
    'fs_login estudiante clave' \
    'fs_cat proyectos/entrega4.txt' \
    'fs_login admin admin' \
    'fs_cat proyectos/entrega4.txt' \
    'fs_rm proyectos/entrega4.txt' \
    'fs_rm proyectos' \
    'fs_ls /' \
    'exit' | "$shell_bin" 2>&1
)"
grep -q 'no se puede leer' <<<"$second_run"
grep -q 'sistema de archivos' <<<"$second_run"
if grep -q '^proyectos/' <<<"$second_run"; then
  echo "El directorio eliminado sigue apareciendo" >&2
  exit 1
fi

rm -f disco_virtual.bin
echo "[OK] Persistencia, directorios, metadatos y permisos"
