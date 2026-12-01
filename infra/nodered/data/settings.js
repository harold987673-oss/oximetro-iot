/**
 * ============================================================================
 *  Configuracion de Node-RED del proyecto.
 *
 *  Lo unico que cambia frente al archivo por defecto es la seccion adminAuth,
 *  y esa es justamente una de las mitigaciones del analisis de superficie de
 *  ataque: Node-RED arranca SIN contrasena, asi que cualquiera en la red abre
 *  el editor en el puerto 1880, ve el token de InfluxDB en claro dentro del
 *  nodo de configuracion y puede modificar o borrar los flujos.
 *  Es el punto de entrada que casi ningun grupo menciona.
 * ============================================================================
 */
module.exports = {
    flowFile: 'flows.json',
    flowFilePretty: true,

    uiPort: process.env.PORT || 1880,
    diagnostics: { enabled: true, ui: true },
    runtimeState: { enabled: false, ui: false },

    logging: {
        console: { level: "info", metrics: false, audit: false }
    },

    exportGlobalContextKeys: false,
    externalModules: {},

    editorTheme: {
        projects: { enabled: false },
        codeEditor: { lib: "monaco" },
        page: { title: "Oximetro IoT - USC" },
        header: { title: "Oximetro de pulso - puente MQTT a InfluxDB" }
    },

    functionGlobalContext: {},
    functionExternalModules: true,
    debugMaxLength: 1000,
    mqttReconnectTime: 5000,
    serialReconnectTime: 15000,

    // ------------------------------------------------------------------
    //  SEGURIDAD DEL EDITOR  --  la mitigacion
    //
    //  Para activarla:
    //    1. Genera el hash de tu clave:
    //         docker compose exec nodered npx node-red admin hash-pw
    //    2. Pega el hash en "password" abajo.
    //    3. Quita los comentarios del bloque adminAuth.
    //    4. docker compose restart nodered
    //
    //  Para la sustentacion: muestra primero el editor abierto sin clave y el
    //  token de InfluxDB visible dentro del nodo de configuracion; despues
    //  activalo y muestra que pide usuario. Es un segundo "antes y despues"
    //  que refuerza el criterio de seguridad y cuesta dos minutos.
    //
    //  El usuario "lector" puede ver los flujos pero no desplegar cambios:
    //  minimo privilegio, el mismo principio del ACL del broker.
    // ------------------------------------------------------------------
    /*
    adminAuth: {
        type: "credentials",
        users: [
            {
                username: "admin",
                password: "$2b$08$PEGA_AQUI_EL_HASH_QUE_TE_DIO_hash-pw",
                permissions: "*"
            },
            {
                username: "lector",
                password: "$2b$08$PEGA_AQUI_OTRO_HASH",
                permissions: "read"
            }
        ]
    },
    */

    // El dashboard en /dashboard queda publico a proposito: es lo que se
    // proyecta. Si tambien quieres protegerlo, usa httpNodeAuth.
    // httpNodeAuth: { user: "oximetro", pass: "$2b$08$..." },
};
