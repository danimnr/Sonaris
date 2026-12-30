<p align="center">
  <img src="assets/logo.png" alt="Sonaris" width="360">
</p>

<h1 align="center">Sonaris</h1>
<p align="center">Modulador de voz en tiempo real para Windows 11, ligero y nativo.</p>

> **En desarrollo.** La app y el instalador único compilan. Falta probar el instalador en un equipo limpio y la llamada real en Discord.

<p align="center"><img src="assets/captura.png" alt="Pantalla principal de Sonaris" width="720"></p>

## Qué hace

Captura tu micrófono, le aplica un efecto y lo entrega a [VB-CABLE](https://vb-cable.com), que Discord u otra app usa como micrófono.

- Voces: original, grave, agudo, robot, radio y eco, con parámetros ajustables.
- Puerta de ruido y escucha de prueba.
- Atajos globales: `Ctrl+Alt+F1`…`F6` cambian de voz, `Ctrl+Alt+F9` activa o desactiva.
- Interfaz con transiciones de elemento compartido, magnification, crossfade y desenfoque ajustable.
- Se queda en la bandeja al cerrar la ventana.

C++20, WASAPI y `Windows.UI.Composition`. Sin Electron, .NET ni navegador embebido.

## Compilar

Necesitas Windows 11 x64, Visual Studio con «Desarrollo para escritorio con C++» y CMake.
## Consumo medido

En un solo equipo, con micrófono real y sin VB-CABLE instalado, promedios de 30 s:

| Estado | CPU (de un núcleo) | RAM privada |
|---|---|---|
| Ventana abierta | 0,05 % | 19 MB |
| En la bandeja | 0,1 % o menos | 6,5 MB |

La latencia de extremo a extremo aún no está medida.


```powershell
powershell -ExecutionPolicy Bypass -File scripts\build.ps1
```

El ejecutable queda en `build\Release\Sonaris.exe`. Para oír tu voz en Discord instala [VB-CABLE](https://vb-cable.com) y elige **CABLE Output** como micrófono. Si los efectos suenan mal, desactiva en Discord la supresión de ruido, la cancelación de eco y la ganancia automática.

`Sonaris.exe --diagnose informe.txt 8` prueba el audio durante 8 segundos y guarda el resultado.


Con `-Installer` (requiere [Inno Setup 6](https://jrsoftware.org/isinfo.php)) descarga el paquete oficial de VB-CABLE, comprueba su SHA-256 y genera `dist\SonarisSetup.exe`, el único archivo que necesita el usuario.
## VB-CABLE

VB-CABLE es un producto de [VB-Audio Software](https://vb-cable.com), no forma parte de Sonaris y **no** está cubierto por su licencia. Es donationware: si te resulta útil, [dona](https://vb-cable.com). El uso profesional en organizaciones requiere licencia ([condiciones](https://vb-audio.com/Services/licensing.htm)).

## Licencia

El código de Sonaris es [MIT](LICENSE).
