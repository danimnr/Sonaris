<p align="center">
  <img src="assets/logo.png" alt="Sonaris" width="360">
</p>

<h1 align="center">Sonaris</h1>
<p align="center">Escúchate en tus auriculares en tiempo real. Ligero y nativo para Windows 11.</p>

> **En desarrollo.** Falta probar el instalador en un equipo limpio, la llamada real en Discord y medir la latencia con hardware.

<p align="center"><img src="assets/captura.png" alt="Pantalla de monitorización de Sonaris" width="720"></p>

## Qué hace

**Monitorización de voz (principal).** Devuelve tu micrófono a tus auriculares, sin mesa de sonido y sin instalar ningún driver.

- Selección de micrófono y auriculares, volumen propio y medidor de nivel.
- Avisa antes de usar una salida que no se identifica como auriculares, para evitar acoples.
- Modos de latencia: automática, mínima, equilibrada y máxima estabilidad.
- Atajo global configurable (`Ctrl+Alt+F8`).

**Modulador de voz (opcional).** Voces grave, aguda, robot, radio y eco hacia [VB-CABLE](https://vb-cable.com), que Discord usa como micrófono. Puedes oírte con la voz original o la modificada.

**Ciclo de vida.** No se inicia con Windows ni instala servicios. Cerrar la ventana sale del todo; minimizar lo deja en la bandeja. Con ambas funciones apagadas no abre ningún dispositivo de audio.

## Compilar

Necesitas Windows 11 x64, Visual Studio con «Desarrollo para escritorio con C++» y CMake.

```powershell
powershell -ExecutionPolicy Bypass -File scripts\build.ps1
```

El ejecutable queda en `build\Release\Sonaris.exe`. Con `-Installer` descarga el paquete oficial de VB-CABLE, comprueba su SHA-256 y genera `dist\Sonaris.msi`. VB-CABLE es una característica opcional del instalador.

El instalador requiere el SDK de .NET y WiX 5:

```powershell
dotnet tool install -g wix --version 5.0.2
wix extension add -g WixToolset.UI.wixext/5.0.2
wix extension add -g WixToolset.Util.wixext/5.0.2
```

## Arquitectura

- C++20, WASAPI y `Windows.UI.Composition`. Sin Electron, .NET ni procesos auxiliares.
- **Un hilo de audio** (MMCSS «Pro Audio»), despertado solo por el evento de captura. Una captura, hasta dos salidas independientes: si una falla, la otra sigue.
- La voz original se escribe **antes** de ejecutar los efectos; el DSP solo existe con el modulador activo.
- **Una sola cola por salida**: el propio búfer del dispositivo. No hay FIFO intermedio que añada retardo, ni hace falta un anillo entre hilos.
- La deriva entre relojes se corrige remuestreando un máximo de ±0,5 %. En modo automático el margen crece si detecta vaciados.
- `IAudioClient3` con el periodo mínimo del dispositivo y modo sin procesado (RAW) cuando el driver lo admite. Nunca modo exclusivo.
- Sin SIMD manual: el efecto más caro tarda 29 µs por paquete de 10 ms.

## Mediciones

Compilación Release, un solo equipo (micrófono y cascos USB Logitech G733, sin VB-CABLE), 30 s por modo, motor sin interfaz:

| Modo | CPU (de un núcleo) | Memoria privada | Hilos | Vaciados / descartes |
|---|---|---|---|---|
| Todo apagado | 0,00 % | 1,6 MB | 1 | — |
| Solo monitorización | 0,26 % | 2,0 MB | 4 | 0 / 0 |
| Solo modulador | 0,16 % | 2,1 MB | 4 | — |
| Ambos | 0,05 % | 2,1 MB | 4 | 0 / 0 |

Las cifras de CPU son tan bajas que la diferencia entre modos queda dentro del error de medida. Sin VB-CABLE, los modos con modulador no incluyen la salida al cable. La interfaz abierta suma memoria.

**La latencia total no está medida** (requiere un cable de bucle). Según las marcas de tiempo de WASAPI, en el equipo de prueba Windows retiene unos 42 ms (10 de captura y 32 de salida), sin contar la radio inalámbrica.

## Limitaciones

- **Con cascos inalámbricos, la monitorización por software tiene un retardo que se nota.** En el equipo de prueba (Logitech G733) los ~29 ms que añaden driver y dispositivo en modo compartido impiden hablar con comodidad. En los G633, G635, G733, G933 y G935 Sonaris usa en su lugar el sidetone del propio casco (orden USB documentada por [HeadsetControl](https://github.com/Sapd/HeadsetControl)): la voz no pasa por el PC. Mantiene el micrófono abierto, sin reproducir nada, para que funcione. Probado en la práctica solo el G733.
- Con Bluetooth la latencia es mucho mayor y Sonaris no puede evitarlo.
- Algunos cascos se anuncian como «Altavoces»: Sonaris pregunta una vez.
- El modo RAW omite los efectos del fabricante (ecualizador o sonido envolvente virtual).
- Sin soporte para lectores de pantalla; sí navegación por teclado.

`Sonaris.exe --diagnose informe.txt 30 both` genera las mediciones (`off`, `monitor`, `modulator`, `both`) con el monitor silenciado.

## VB-CABLE

VB-CABLE es un producto de [VB-Audio Software](https://vb-cable.com), no forma parte de Sonaris y **no** está cubierto por su licencia. Es donationware: si te resulta útil, [dona](https://vb-cable.com). El uso profesional en organizaciones requiere licencia ([condiciones](https://vb-audio.com/Services/licensing.htm)).

## Licencia

El código de Sonaris es [MIT](LICENSE).
