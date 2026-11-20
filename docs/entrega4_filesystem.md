# Entrega 4: sistema de archivos virtual

## Diseño físico

`disco_virtual.bin` tiene 256 bloques de 256 bytes. El bloque 0 contiene el
superblock; los bloques 1 a 4 almacenan hasta 16 usuarios; el bloque 5 es el
bitmap de bloques; los bloques 6 a 28 contienen la tabla fija de 64 i-nodos; y
los bloques 29 a 255 son datos.

Cada i-nodo registra tipo, modo, propietario, grupo, tamaño, timestamps y hasta
ocho bloques directos. Los directorios son archivos de entradas fijas de
32 bytes con la relación nombre → i-nodo. El i-nodo 0 es la raíz.

## Protección

La sesión comienza como `admin`. `fs_login usuario clave` valida credenciales
persistidas en el contenedor. Los modos se expresan en octal, por ejemplo
`fs_chmod datos.txt 0600`. El propietario usa los bits de usuario y el resto
usa los bits de otros; `admin` puede administrar todos los recursos. Se validan
lectura, escritura y ejecución antes de listar, leer, modificar, cambiar de
directorio o eliminar.

## Persistencia y errores

El contenedor se crea al iniciar el shell si no existe y se sincroniza al
ejecutar `exit`, recibir EOF o `fs_umount`. Un número mágico y una versión
rechazan archivos incompatibles. Las operaciones que exceden el límite de
bloques, i-nodos o entradas de directorio producen un error explícito.

## Demostración

```text
fs_mkdir demo
fs_touch demo/hola
fs_write demo/hola Entrega 4
fs_stat demo/hola
fs_login admin admin
fs_chmod demo/hola 0600
fs_cat demo/hola
```

La prueba automatizada `make test-filesystem` comprueba creación, escritura,
lectura, metadatos, persistencia, autenticación, permisos y eliminación.
