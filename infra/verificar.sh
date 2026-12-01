#!/usr/bin/env bash
# ============================================================================
#  Comprueba las cuatro piezas del stack, una por una, y dice exactamente que
#  arreglar cuando algo falla.
#
#  Correlo despues de ./levantar.sh y otra vez el lunes antes de sustentar.
# ============================================================================
set -uo pipefail
cd "$(dirname "$0")"
[[ -f .env ]] && { set -a; source ./.env; set +a; }

OK=0; FALLOS=0
ok()   { printf '  \033[32mOK\033[0m    %s\n' "$*"; OK=$((OK+1)); }
mal()  { printf '  \033[31mFALLA\033[0m %s\n' "$*"; FALLOS=$((FALLOS+1)); }
nota() { printf '        %s\n' "$*"; }
tit()  { printf '\n\033[1m%s\033[0m\n' "$*"; }

if docker compose version >/dev/null 2>&1; then DC="docker compose"; else DC="docker-compose"; fi

echo "============================================================"
echo " Verificacion del stack del oximetro"
echo "============================================================"

# ---------------------------------------------------------------- contenedores
tit "1. Contenedores"
for c in ox-mosquitto ox-influxdb ox-nodered ox-grafana; do
  estado=$(docker inspect -f '{{.State.Status}}' "$c" 2>/dev/null || echo "ausente")
  if [[ "$estado" == "running" ]]; then ok "$c"
  else
    mal "$c esta '$estado'"
    nota "Mira el log con:  $DC logs $c --tail 40"
  fi
done

# ------------------------------------------------------------------- mosquitto
tit "2. Mosquitto"
PUERTO=1883
[[ "${MOSQUITTO_CONF:-mosquitto.conf}" == "mosquitto-segura.conf" ]] && PUERTO=8883
if [[ $PUERTO == 1883 ]]; then
  if docker exec ox-mosquitto mosquitto_pub -h localhost -p 1883 -t prueba/stack -m ok 2>/dev/null; then
    ok "acepta publicaciones en 1883"
  else
    mal "no acepta publicaciones en 1883"
    nota "$DC logs ox-mosquitto --tail 30"
  fi
else
  if [[ -s mosquitto/certs/server.crt ]]; then
    ok "modo seguro, certificado presente"
    FIN=$(openssl x509 -in mosquitto/certs/server.crt -noout -enddate 2>/dev/null | cut -d= -f2)
    nota "el certificado vence el $FIN"
    SAN=$(openssl x509 -in mosquitto/certs/server.crt -noout -text 2>/dev/null | grep -A1 "Subject Alternative Name" | tail -1 | xargs)
    nota "SAN del certificado: ${SAN:-ninguno}"
    [[ -z "$SAN" ]] && mal "el certificado NO tiene SAN: el ESP32 lo va a rechazar"
  else
    mal "modo seguro pero sin certificados"
    nota "./levantar.sh --certificados <IP-de-tu-PC>"
  fi
  if [[ -s mosquitto/config/passwords.txt ]]; then ok "passwords.txt tiene usuarios"
  else mal "passwords.txt vacio -> ./levantar.sh --usuarios"; fi
fi

# -------------------------------------------------------------------- influxdb
tit "3. InfluxDB"
if curl -fs http://localhost:8086/health >/dev/null 2>&1; then
  ok "responde en 8086"
  if [[ -n "${INFLUX_TOKEN:-}" ]]; then
    RES=$(curl -fs -XPOST "http://localhost:8086/api/v2/query?org=${INFLUX_ORG}" \
      -H "Authorization: Token ${INFLUX_TOKEN}" \
      -H "Content-Type: application/vnd.flux" \
      -d "from(bucket:\"${INFLUX_BUCKET}\") |> range(start:-10m)
          |> filter(fn:(r)=>r._measurement==\"oximetro\" and r._field==\"bpm\")
          |> count()" 2>/dev/null | tail -2 | head -1)
    N=$(echo "$RES" | awk -F, '{print $(NF-0)}' | tr -d '\r' | xargs)
    if [[ -n "$N" && "$N" =~ ^[0-9]+$ && "$N" -gt 0 ]]; then
      ok "hay $N muestras de bpm en los ultimos 10 minutos"
    else
      mal "el bucket '${INFLUX_BUCKET}' no tiene datos de bpm recientes"
      nota "Causas, en orden de frecuencia:"
      nota "  a) el ESP32 no esta publicando -> mira su Monitor Serie"
      nota "  b) Node-RED no esta escribiendo -> barra de depuracion en :1880"
      nota "  c) el ts del ESP32 es incorrecto -> revisa que diga 'NTP: OK'"
    fi
  else
    mal "INFLUX_TOKEN vacio en .env"
  fi
else
  mal "no responde en 8086"
  nota "La primera vez tarda ~20 s en inicializarse. Reintenta."
fi

# --------------------------------------------------------------------- nodered
tit "4. Node-RED"
if curl -fs http://localhost:1880/ >/dev/null 2>&1; then
  ok "responde en 1880"
  if curl -fs http://localhost:1880/dashboard >/dev/null 2>&1; then ok "el dashboard responde en /dashboard"
  else mal "/dashboard no responde: falta desplegar el flujo (boton Deploy)"; fi
else
  mal "no responde en 1880"
  nota "$DC logs ox-nodered --tail 40"
  nota "Si dice EACCES: chmod -R a+rwX nodered/data"
fi

# --------------------------------------------------------------------- grafana
tit "5. Grafana"
if curl -fs http://localhost:3000/api/health >/dev/null 2>&1; then
  ok "responde en 3000"
  DS=$(curl -fs -u "${GRAFANA_USER:-admin}:${GRAFANA_PASSWORD:-admin}" \
       http://localhost:3000/api/datasources 2>/dev/null)
  if echo "$DS" | grep -q "InfluxDB-Oximetro"; then ok "datasource InfluxDB-Oximetro aprovisionado"
  else mal "no encuentro el datasource: revisa grafana/provisioning/datasources/"; fi
else
  mal "no responde en 3000"
fi

# ----------------------------------------------------------------- flujo MQTT
tit "6. Flujo de datos de extremo a extremo"
if [[ $PUERTO == 1883 ]]; then
  TOPIC="usc/iot/proyecto/grupo05/esp32/oximetro01/telemetria"
  MSG=$(docker exec ox-mosquitto timeout 6 mosquitto_sub -h localhost -p 1883 -t "$TOPIC" -C 1 2>/dev/null)
  if [[ -n "$MSG" ]]; then
    ok "llega telemetria del ESP32"
    nota "${MSG:0:110}"
    echo "$MSG" | grep -q '"ts"' || mal "al JSON le falta el campo ts: Node-RED lo va a descartar"
  else
    mal "no llega telemetria en 6 s"
    nota "  a) el ESP32 no esta encendido o no se conecto al WiFi"
    nota "  b) MQTT_BROKER en config.h apunta a otra IP"
    nota "  c) el PC y el ESP32 estan en redes distintas"
    nota "  d) el firewall del PC bloquea el 1883 entrante"
  fi
else
  TOPIC="usc/iot/proyecto/grupo05/esp32/oximetro01/telemetria"
  nota "modo TLS (8883): verifica suscripcion con usuario dashboard:"
  nota "  docker exec ox-mosquitto mosquitto_sub --cafile /mosquitto/certs/ca.crt -h localhost -p 8883 -u dashboard -P <clave> -t ${TOPIC} -C 1"
fi

echo
echo "============================================================"
printf " %d correctas, %d fallas\n" "$OK" "$FALLOS"
echo "============================================================"
[[ $FALLOS -eq 0 ]] && printf '\033[32m El stack esta listo.\033[0m\n' || printf '\033[31m Revisa las fallas de arriba antes de seguir.\033[0m\n'
exit 0
