# 🛩️ Turbomeca Astazou XVI — Cluster de Instrumentos

Este repositorio contiene el diseño de hardware (esquemáticos, layout de PCB, BOM) y firmware del **Cluster de Instrumentos Digital** para el motor turbohélice **Turbomeca Astazou XVI**.

---

## 📐 Descripción del Proyecto

El objetivo principal es adquirir, acondicionar y visualizar en tiempo real los parámetros operativos críticos de la turbina **Turbomeca Astazou XVI** (régimen de giro de turbina, temperatura de gases de escape y presión de aceite), reemplazando o complementando la instrumentación analógica original de cabina mediante un módulo electrónico dedicado.

---

## ⚙️ Arquitectura de Sensores y Ecuaciones de Conversión

El sistema está diseñado para interactuar directamente con los transductores originales de la turbina **Astazou XVI**:

| Variable | Sensor / Transductor | Rango Físico | Señal Eléctrica / Interfaz | Etapa de Acondicionamiento |
| :--- | :--- | :--- | :--- | :--- |
| **RPM (Turbina)** | Dínamo taquimétrico + caja reductora | Relación $1 : 10.34482$ | Señal AC / Pulsos ($300\text{ RPM}_{\text{dínamo}} = 10\text{ Hz}$) | Acondicionamiento de cruce por cero / Schmitt Trigger |
| **EGT (Temp. Gases de Escape)** | Termocupla Tipo K (Chromel-Alumel) | $0\text{ °C}$ a $800\text{ °C}$ | Tensión termoeléctrica ($\approx 0\text{ mV}$ a $33.28\text{ mV}$) | Módulo conversor **MAX6675** (SPI + compensación CJC) |
| **Presión de Aceite** | Transmisor resistivo variable | $0\text{ bar}$ a $2\text{ bar}$ | Resistencia variable: $13\ \Omega$ a $120\ \Omega$ | Fuente de corriente constante / Puente divisor + ADC |

### 1. Cálculo de RPM (Dínamo Taquimétrico y Caja Reductora)
El dínamo taquimétrico entrega una señal alterna cuya frecuencia es proporcional a su velocidad de giro, acoplado al eje de la turbina a través de una caja de engranajes reductores con relación $1 / 10.34482$:

* **Calibración base del dínamo:** $300\text{ RPM}_{\text{dínamo}} \equiv 10\text{ Hz}$ (es decir, $30\text{ RPM}_{\text{dínamo}}$ por cada $1\text{ Hz}$, o $2\text{ ciclos por revolución}$).
* **Relación de reducción mecánica:**
  $$\text{RPM}_{\text{dínamo}} = \text{RPM}_{\text{turbina}} \times \frac{1}{10.34482}$$
* **Frecuencia medida en función de las RPM de la turbina:**
  $$f\text{ [Hz]} = \frac{\text{RPM}_{\text{turbina}}}{10.34482 \times 30} \approx \frac{\text{RPM}_{\text{turbina}}}{310.3446}$$
* **Cálculo inverso en firmware (a partir de la frecuencia medida $f$):**
  $$\text{RPM}_{\text{turbina}} = f\text{ [Hz]} \times 30 \times 10.34482 = f\text{ [Hz]} \times 310.3446$$

*(Ejemplo de verificación: a $31\,034\text{ RPM}$ de turbina, el dínamo gira a $3\,000\text{ RPM}$ y entrega exactamente $100\text{ Hz}$).*

### 2. Temperatura de Gases de Escape (EGT)
* **Sensor:** Termocupla **Tipo K**.
* **Rango operativo máximo:** **$800\text{ °C}$** (dentro del rango nativo del **MAX6675**, que mide de $0\text{ °C}$ a $1024\text{ °C}$ con resolución de $0.25\text{ °C}$ / $12\text{ bits}$).
* **Interfaz:** Bus **SPI** de solo lectura (`SCK`, `CS`, `SO`) con compensación interna de junta fría (*Cold-Junction Compensation*) y detección de termocupla abierta.

### 3. Presión de Aceite
* **Rango de presión:** **$0\text{ bar}$ a $2\text{ bar}$**.
* **Rango resistivo del sensor:** **$13\ \Omega$** ($0\text{ bar}$) a **$120\ \Omega$** ($2\text{ bar}$).
* **Ecuación lineal de conversión (aproximación lineal):**
  $$P\text{ [bar]} = \frac{R_{\text{medida}} - 13\ \Omega}{120\ \Omega - 13\ \Omega} \times 2\text{ bar} = \frac{R_{\text{medida}} - 13}{107} \times 2$$
* **Consideración de hardware:** Se recomienda utilizar una fuente de corriente constante de baja intensidad (ej. $10\text{ mA}$, generando entre $130\text{ mV}$ y $1.20\text{ V}$) para evitar el autocalentamiento del elemento resistivo y linealizar directamente la lectura en el ADC.

---

## 📂 Estructura del Repositorio

```text
Turbomeca-Astazou-XVI/
├── hardware/               # Archivos fuente CAD (KiCad / Altium) - Esquemáticos y PCB
├── fabrication/            # Archivos Gerber, Drill, Pick & Place y planos de ensamblaje
├── bom/                    # Lista de materiales (Bill of Materials) y hojas de datos
├── firmware/               # Código fuente del microcontrolador (adquisición, DSP y display)
├── docs/                   # Diagramas en bloques, pinout de conectores y curvas de calibración
└── README.md               # Documentación principal del proyecto
```

---

## 🌿 Estructura de Ramas

Este repositorio sigue una convención de dos ramas principales:

| Rama | Propósito |
| :--- | :--- |
| `main` | Código y hardware estable/validado. Nunca se pushea directo. Solo acepta merges vía PR aprobada por un docente. |
| `develop` | Rama de integración. Cualquier becario puede hacer merge vía PR sin requerir aprobación. |

Las ramas de trabajo se crean a partir de `develop` con nombres descriptivos:
* `feature/nombre-de-la-funcionalidad` *(ej. `feature/lectura-max6675`)*
* `fix/descripcion-del-bug` *(ej. `fix/filtro-dinamo-rpm`)*
* `docs/lo-que-se-documenta` *(ej. `docs/curva-presion-aceite`)*

---

## 🔄 Flujo de Trabajo

`[rama feature]` → PR → `[develop]` → PR (aprobación docente) → `[main]`

1. **Creá tu rama desde `develop`:**
   ```bash
   git checkout develop
   git pull origin develop
   git checkout -b feature/mi-feature
   ```
2. **Trabajá en tu rama y commiteá con mensajes descriptivos:**
   ```bash
   git commit -m "feat: implementa cálculo de RPM desde dínamo taquimétrico"
   ```
3. **Abrí una *Pull Request* hacia `develop` cuando terminés.**
4. **Una vez integrado en `develop` y validado, un docente abre la PR hacia `main`.**

> ⚠️ **Nunca pushear directamente a `main` ni a `develop`.** Siempre trabajar desde ramas propias y abrir PR.

---

## 📋 Convención de Commits

Usamos una convención simple basada en prefijos:

| Prefijo | Cuándo usarlo |
| :--- | :--- |
| `feat:` | Nueva funcionalidad o bloque de hardware/firmware |
| `fix:` | Corrección de bug o error de diseño |
| `docs:` | Cambios en documentación |
| `refactor:` | Refactorización sin cambio de comportamiento |
| `chore:` | Tareas de mantenimiento, dependencias o BOM |

---

## 👥 Equipo

| Rol | Responsabilidades en GitHub |
| :--- | :--- |
| **Docentes** | Aprueban PRs hacia `main`, administran la organización |
| **Becarios** | Crean ramas, abren PRs hacia `develop`, participan en revisiones |

---

## 🔗 Recursos

* [Organización en GitHub (impatrq)](https://github.com/impatrq)
* [Repositorio del proyecto](https://github.com/impatrq/Turbomeca-Astazou-XVI)
