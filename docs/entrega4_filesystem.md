# Entrega 4: sistema de archivos virtual

## Diseño físico

`disco_virtual.bin` tiene 256 bloques de 256 bytes. El bloque 0 contiene el
superbloque. Los bloques 1 a 4 almacenan hasta 16 usuarios, el bloque 5 contiene
el mapa de bits y los bloques 6 a 28 contienen la tabla fija de 64 i-nodos.
Los bloques 29 a 255 almacenan datos.

Cada i-nodo registra tipo, modo, propietario, grupo, tamaño, fechas y hasta
ocho bloques directos. Los directorios son archivos de entradas fijas de
32 bytes con la relación nombre → i-nodo. El i-nodo 0 es la raíz. Cada
directorio nuevo guarda las entradas `.` y `..`. Al eliminar un archivo o
directorio vacío se liberan su i-nodo y sus bloques.

## Protección

Cada montaje comienza sin una sesión autenticada. `fs_login usuario clave`
valida las credenciales persistidas en el contenedor y ubica al usuario en la
raíz. `fs_whoami` consulta la sesión y `fs_logout` la cierra.

El simulador aplica bits de propietario y de otros. Por ejemplo,
`fs_chmod datos.txt 0600` reserva la lectura y escritura al propietario y al
administrador. Para atravesar un directorio se exige ejecución. Para listar,
se exige lectura y ejecución. Para crear o quitar una entrada, se exige
escritura y ejecución en el directorio que la contiene.

La autenticación protege las operaciones `fs_*` dentro del simulador. Las
credenciales se guardan en el contenedor en texto plano, por lo que este
formato está pensado para la práctica de clase.

## Persistencia y errores

El contenedor por defecto se crea al iniciar el shell si no existe. El tamaño,
el número mágico y la versión se validan al montar. Las operaciones guardan
los cambios en el contenedor y el shell lo cierra al ejecutar `exit`, recibir
EOF o usar `fs_umount`. El agotamiento de bloques, i-nodos o entradas de
directorio produce un error explícito. `make clean` conserva el disco virtual.

## Demostración integrada

Desde la raíz del repositorio en Linux o WSL, compila y abre el shell.

```sh
make -B all
./mi_shell
```

Estos comandos muestran la redirección del shell, el productor-consumidor y
la simulación de Round Robin con memoria paginada LRU.

```text
echo Entrega-1 > /tmp/coreos-demo.txt
cat < /tmp/coreos-demo.txt
./fase2_concurrente
./fase3_integrada -q 1 -m 2 -f 5 1:0:4:0,256 2:0:4:0,256
```

Para el filesystem, monta un contenedor con un nombre libre. El ejemplo usa
`demo-entrega4.bin` y su cuenta inicial `admin`.

```text
fs_mount demo-entrega4.bin
fs_whoami
fs_login admin admin
fs_adduser estudiante clave-demo
fs_mkdir demo
fs_cd demo
fs_touch hola
fs_write hola Entrega 4
fs_chmod hola 0600
fs_stat hola
fs_cd ..
fs_umount
fs_mount demo-entrega4.bin
fs_login estudiante clave-demo
fs_ls /demo
fs_cat /demo/hola
fs_login admin admin
fs_cat /demo/hola
fs_rm /demo/hola
fs_rm /demo
fs_ls /
exit
```

Después de remontar, `estudiante` puede listar el directorio pero recibe un
error al leer el archivo. Al autenticarse como `admin`, el texto sigue
disponible y la raíz queda vacía al terminar la eliminación.

## Evidencia para el informe y la presentación

La suite completa (`make -B test`) y la demostración integrada se ejecutaron
con éxito en Ubuntu sobre WSL 2. `make test-filesystem` usa un disco temporal
para que la prueba se pueda repetir sin tocar el contenedor de trabajo.

| Criterio de la rúbrica | Evidencia que se puede mostrar |
| --- | --- |
| Sistema de archivos (8 pts) | `fs_stat /demo/hola` muestra el i-nodo, tamaño, bloques, propietario y modo. La prueba llena el disco, comprueba el error de espacio insuficiente y completa una escritura posterior con los bloques que seguían libres. |
| Seguridad y control de acceso (6 pts) | Después de montar, `fs_whoami` muestra `Sin sesion`. Con modo `0600`, `estudiante` puede listar `/demo` y recibe un error al leer `hola`. `admin` lee el contenido. La prueba también comprueba el permiso de ejecución en directorios intermedios. |
| Directorios y montaje (4 pts) | `fs_cd ..` vuelve al padre. Tras desmontar y remontar se conservan el archivo y su modo. Al eliminar el contenido y su directorio, el listado de la raíz queda vacío. |
| Demostración integrada (2 pts) | Desde `mi_shell` se muestran la redirección, el productor-consumidor, Round Robin con memoria LRU y las operaciones del filesystem. |
