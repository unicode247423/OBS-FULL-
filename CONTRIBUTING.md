# Contribuir a PRO para OBS Studio

¡Gracias por querer mejorar PRO para OBS Studio! Antes de enviar cambios:

## Acuerdo de contribución

Al enviar un *pull request*, parche, traducción o cualquier otra contribución a este repositorio:

1. Confirmas que es obra tuya (o que tienes derecho a aportarla).
2. Aceptas que se publique bajo la licencia del proyecto: [LICENSE](LICENSE) (la carpeta `plugin/` bajo GPL-2.0-or-later).
3. Concedes a **Nathanael Diaz**, autor del proyecto, permiso permanente, mundial y gratuito para usar, modificar y
   licenciar tu contribución bajo esta u otras licencias, incluidas licencias comerciales. Se mantiene tu crédito
   en el historial y en las notas de la versión.

Esto permite que el proyecto original siga teniendo un único titular de derechos.

## Cómo trabajar

- Abre primero un *issue* para cambios grandes y explica qué quieres mejorar.
- Un *pull request* por tema; describe qué cambia y cómo lo has probado.
- Nada de claves de API, contraseñas ni datos personales en el código ni en los registros.
- No borres ni sobrescribas vídeos del usuario: cualquier borrado debe pedir confirmación o depender de una regla
  que el usuario active.
- El plugin (`plugin/`) debe seguir siendo ligero: el trabajo pesado va en el motor, el panel o la visión, fuera de OBS.
- Añade o actualiza pruebas en `tests/` cuando cambies lógica.
- Estilo: C11 en el plugin y C++17 en el motor y el panel; textos de la interfaz en español.

## Versiones derivadas (forks)

Puedes publicar tu propia versión siempre que cumplas la licencia: misma licencia, sin uso comercial, crédito
visible «basado en PRO para OBS Studio, de Nathanael Diaz» con enlace a este repositorio, y sin presentarla como la
versión oficial.
