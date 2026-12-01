# ============================================================================
#  Node-RED con los nodos que el proyecto necesita ya instalados.
#
#  Se construye una imagen propia en vez de instalar desde la paleta de la
#  interfaz para que el stack sea reproducible: cualquiera clona el
#  repositorio, hace "docker compose up" y tiene exactamente los mismos nodos
#  y las mismas versiones. Instalar a mano desde la paleta funciona, pero no
#  queda registrado en ninguna parte y el dia de la sustentacion no se puede
#  reconstruir si algo se rompe.
# ============================================================================
FROM nodered/node-red:4.0

# node-red-contrib-influxdb       escribe en InfluxDB 2.x
# @flowfuse/node-red-dashboard    Dashboard 2.0 (el 1.0 esta descontinuado)
RUN npm install --no-audit --no-update-notifier --no-fund --save \
      node-red-contrib-influxdb@0.7.0 \
      @flowfuse/node-red-dashboard@1.19.0
