package io.github.qilin1066.mkdd;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.function.BinaryOperator;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

// The app's words in the phone's language: German, French, Spanish, Italian, Dutch or Portuguese, as the
// game's settings menu (mkdd/src/menu_text.cpp). The English text is written where it is said and is the
// key here; {0} to {3} stand for what changes (a size, a count). What has no line, a rare error, stays English.
final class Say {
    private Say() {}
    static final String[] LANGUAGES = {"en", "de", "fr", "es", "it", "nl", "pt"};
    static final String[][] TEXTS = {
        {"Settings", "Einstellungen", "Réglages", "Ajustes", "Impostazioni", "Instellingen", "Definições"},
        {"Close", "Schließen", "Fermer", "Cerrar", "Chiudi", "Sluiten", "Fechar"},
        {"Game controls and settings", "Spielsteuerung und Einstellungen", "Commandes du jeu et réglages", "Controles del juego y ajustes",
         "Comandi del gioco e impostazioni", "Spelbesturing en instellingen", "Controlos do jogo e definições"},
        {"Drag each control to where your thumbs are.", "Zieh jede Taste dorthin, wo deine Daumen liegen.", "Faites glisser chaque commande sous vos pouces.",
         "Arrastra cada control hasta donde tengas los pulgares.", "Trascina ogni comando dove hai i pollici.", "Sleep elke knop naar waar je duimen zijn.",
         "Arrasta cada controlo para onde tens os polegares."},
        {"Usual places", "Übliche Plätze", "Places habituelles", "Posiciones habituales", "Posizioni abituali", "Gewone plaatsen", "Posições habituais"},
        {"Done", "Fertig", "Terminé", "Listo", "Fatto", "Klaar", "Concluído"},
        {"Experimental Android build\nAndroid 13+ · ARM64 · Vulkan 1.3", "Experimentelle Android-Version\nAndroid 13+ · ARM64 · Vulkan 1.3",
         "Version Android expérimentale\nAndroid 13+ · ARM64 · Vulkan 1.3", "Versión experimental para Android\nAndroid 13+ · ARM64 · Vulkan 1.3",
         "Versione sperimentale per Android\nAndroid 13+ · ARM64 · Vulkan 1.3", "Experimentele Android-versie\nAndroid 13+ · ARM64 · Vulkan 1.3",
         "Versão experimental para Android\nAndroid 13+ · ARM64 · Vulkan 1.3"},
        {"Choose your own USA game image. The app will copy it and build the game on this device.",
         "Wähle dein eigenes US-Spielabbild. Die App kopiert es und baut das Spiel auf diesem Gerät.",
         "Choisissez votre propre image du jeu américain. L'application la copie et construit le jeu sur cet appareil.",
         "Elige tu propia imagen del juego de EE. UU. La aplicación la copia y prepara el juego en este dispositivo.",
         "Scegli la tua immagine del gioco USA. L'app la copia e costruisce il gioco su questo dispositivo.",
         "Kies je eigen Amerikaanse spelimage. De app kopieert die en bouwt het spel op dit apparaat.",
         "Escolhe a tua própria imagem do jogo dos EUA. A aplicação copia-a e constrói o jogo neste dispositivo."},
        {"Choose the same USA game image you used on your PC. It is saved on this phone, so allow space for a full copy.",
         "Wähle dasselbe US-Spielabbild wie auf deinem PC. Es wird auf diesem Telefon gespeichert: Lass Platz für eine ganze Kopie.",
         "Choisissez la même image du jeu américain que sur votre PC. Elle est enregistrée sur ce téléphone : prévoyez la place d'une copie entière.",
         "Elige la misma imagen del juego de EE. UU. que usaste en tu PC. Se guarda en este teléfono: deja espacio para una copia completa.",
         "Scegli la stessa immagine del gioco USA usata sul PC. Viene salvata su questo telefono: lascia spazio per una copia intera.",
         "Kies dezelfde Amerikaanse spelimage als op je pc. Die wordt op deze telefoon bewaard: houd ruimte vrij voor een hele kopie.",
         "Escolhe a mesma imagem do jogo dos EUA que usaste no PC. Fica guardada neste telemóvel: deixa espaço para uma cópia inteira."},
        {"Play", "Spielen", "Jouer", "Jugar", "Gioca", "Spelen", "Jogar"},
        {"Build game", "Spiel bauen", "Construire le jeu", "Preparar el juego", "Costruisci il gioco", "Spel bouwen", "Construir o jogo"},
        {"Stop", "Anhalten", "Arrêter", "Detener", "Ferma", "Stoppen", "Parar"},
        {"Choose game image", "Spielabbild wählen", "Choisir l'image du jeu", "Elegir la imagen del juego", "Scegli l'immagine del gioco", "Spelimage kiezen", "Escolher a imagem do jogo"},
        {"Change game image", "Anderes Spielabbild wählen", "Changer l'image du jeu", "Cambiar la imagen del juego", "Cambia l'immagine del gioco", "Andere spelimage kiezen", "Mudar a imagem do jogo"},
        {"Ready to play", "Bereit zum Spielen", "Prêt à jouer", "Listo para jugar", "Pronto per giocare", "Klaar om te spelen", "Pronto a jogar"},
        {"The build was interrupted: Build game goes on from there", "Der Bau wurde unterbrochen: Mit „Spiel bauen“ geht es dort weiter", "La construction a été interrompue : elle reprendra là où elle en était",
         "La preparación se interrumpió: continuará desde ahí", "La costruzione è stata interrotta: riprenderà da lì", "Het bouwen is onderbroken: het gaat verder waar het was", "A construção foi interrompida: continua a partir daí"},
        {"Ready to build your game", "Bereit, dein Spiel zu bauen", "Prêt à construire votre jeu", "Listo para preparar tu juego", "Pronto a costruire il gioco", "Klaar om je spel te bouwen", "Pronto a construir o teu jogo"},
        {"Choose your game to get started", "Wähle zuerst dein Spiel", "Choisissez votre jeu pour commencer", "Elige tu juego para empezar", "Scegli il tuo gioco per iniziare", "Kies eerst je spel", "Escolhe o teu jogo para começar"},
        {"The device's storage isn't available right now, and the game is on it. If this stays so, restart the device.",
         "Der Speicher des Geräts ist gerade nicht verfügbar, und das Spiel liegt darauf. Bleibt es so, starte das Gerät neu.",
         "Le stockage de l'appareil n'est pas disponible pour le moment, et le jeu s'y trouve. Si cela persiste, redémarrez l'appareil.",
         "El almacenamiento del dispositivo no está disponible ahora y el juego está en él. Si sigue así, reinicia el dispositivo.",
         "La memoria del dispositivo non è disponibile in questo momento, e il gioco si trova lì. Se continua così, riavvia il dispositivo.",
         "De opslag van het apparaat is nu niet beschikbaar, en het spel staat daarop. Blijft dat zo, start het apparaat dan opnieuw op.",
         "O armazenamento do dispositivo não está disponível neste momento, e o jogo está nele. Se continuar assim, reinicia o dispositivo."},
        {"The last game is still ending…", "Das letzte Spiel wird noch beendet …", "La dernière partie se termine encore…", "La última partida aún se está cerrando…", "L'ultima partita si sta ancora chiudendo…", "Het vorige spel wordt nog afgesloten…", "O último jogo ainda está a terminar…"},
        {"A file can't be read or written any more. If what you chose is on an SD card or a USB drive, put that back in, then choose it again.",
         "Eine Datei kann nicht mehr gelesen oder geschrieben werden. Liegt deine Auswahl auf einer SD-Karte oder einem USB-Laufwerk, steck es wieder ein und wähle sie noch einmal.",
         "Un fichier ne peut plus être lu ou écrit. Si votre choix est sur une carte SD ou une clé USB, remettez-la, puis choisissez-le de nouveau.",
         "Un archivo ya no se puede leer ni escribir. Si lo que elegiste está en una tarjeta SD o una unidad USB, vuelve a ponerla y elígelo otra vez.",
         "Un file non si può più leggere o scrivere. Se quello che hai scelto è su una scheda SD o un'unità USB, reinseriscila e sceglilo di nuovo.",
         "Een bestand kan niet meer worden gelezen of geschreven. Staat je keuze op een SD-kaart of USB-station, plaats die dan terug en kies opnieuw.",
         "Um ficheiro já não pode ser lido ou escrito. Se o que escolheste está num cartão SD ou numa unidade USB, volta a colocá-lo e escolhe outra vez."},
        {"The saves file can't be read: it is damaged, or wasn't copied whole.", "Die Spielstanddatei kann nicht gelesen werden: Sie ist beschädigt oder wurde nicht ganz kopiert.",
         "Le fichier des sauvegardes est illisible : il est endommagé ou n'a pas été copié en entier.", "No se puede leer el archivo de partidas: está dañado o no se copió entero.",
         "Il file dei salvataggi non si può leggere: è danneggiato o non è stato copiato per intero.", "Het bestand met opgeslagen spellen kan niet worden gelezen: het is beschadigd of niet helemaal gekopieerd.",
         "O ficheiro dos jogos guardados não pode ser lido: está danificado ou não foi copiado por inteiro."},
        {"Use touch controls", "Touch-Steuerung verwenden", "Utiliser les commandes tactiles", "Usar los controles táctiles", "Usa i comandi touch", "Aanraakbesturing gebruiken", "Usar os controlos táteis"},
        {"Feel each press", "Jeden Druck spüren", "Vibrer à chaque appui", "Vibrar con cada pulsación", "Vibra a ogni pressione", "Elke druk voelen", "Vibrar a cada toque"},
        {"Arrange the touch controls…", "Touch-Steuerung anordnen …", "Disposer les commandes tactiles…", "Colocar los controles táctiles…", "Disponi i comandi touch…", "Aanraakbesturing indelen…", "Dispor os controlos táteis…"},
        {"Touch controls' size", "Größe der Touch-Steuerung", "Taille des commandes tactiles", "Tamaño de los controles táctiles", "Dimensione dei comandi touch", "Grootte van de aanraakbesturing", "Tamanho dos controlos táteis"},
        {"Touch controls' strength", "Deckkraft der Touch-Steuerung", "Opacité des commandes tactiles", "Opacidad de los controles táctiles", "Opacità dei comandi touch", "Dekking van de aanraakbesturing", "Opacidade dos controlos táteis"},
        {"Remove the game from this device…", "Spiel von diesem Gerät entfernen …", "Retirer le jeu de cet appareil…", "Quitar el juego de este dispositivo…", "Rimuovi il gioco da questo dispositivo…", "Spel van dit apparaat verwijderen…", "Remover o jogo deste dispositivo…"},
        {"Controls & setup help", "Hilfe zu Steuerung und Einrichtung", "Aide : commandes et installation", "Ayuda: controles y preparación", "Aiuto: comandi e preparazione", "Hulp bij besturing en installatie", "Ajuda: controlos e preparação"},
        {"Save troubleshooting log", "Fehlerprotokoll speichern", "Enregistrer le journal de dépannage", "Guardar el registro de problemas", "Salva il registro dei problemi", "Probleemlogboek opslaan", "Guardar o registo de problemas"},
        {"Export saves", "Spielstände exportieren", "Exporter les sauvegardes", "Exportar las partidas", "Esporta i salvataggi", "Opgeslagen spellen exporteren", "Exportar os jogos guardados"},
        {"Import saves", "Spielstände importieren", "Importer des sauvegardes", "Importar partidas", "Importa i salvataggi", "Opgeslagen spellen importeren", "Importar jogos guardados"},
        {"Choose the zip", "ZIP wählen", "Choisir le zip", "Elegir el zip", "Scegli lo zip", "Zip kiezen", "Escolher o zip"},
        {"Cancel", "Abbrechen", "Annuler", "Cancelar", "Annulla", "Annuleren", "Cancelar"},
        {"Remove", "Entfernen", "Retirer", "Quitar", "Rimuovi", "Verwijderen", "Remover"},
        {"OK", "OK", "OK", "Aceptar", "OK", "OK", "OK"},
        {"Close the game first", "Schließe zuerst das Spiel", "Fermez d'abord le jeu", "Cierra antes el juego", "Chiudi prima il gioco", "Sluit eerst het spel", "Fecha primeiro o jogo"},
        {"The game is still open. Quit it from its settings menu first.", "Das Spiel ist noch offen. Beende es zuerst in seinen Einstellungen.", "Le jeu est encore ouvert. Quittez-le d'abord depuis ses paramètres.", "El juego sigue abierto. Ciérralo antes desde sus ajustes.", "Il gioco è ancora aperto. Esci prima dalle sue impostazioni.", "Het spel is nog open. Sluit het eerst via zijn instellingen.", "O jogo ainda está aberto. Saia primeiro pelas suas definições."},
        {"The game is still open. Quit it from its settings menu, then import the saves.", "Das Spiel ist noch offen. Beende es in seinen Einstellungen und importiere dann die Spielstände.",
         "Le jeu est encore ouvert. Quittez-le depuis ses réglages, puis importez les sauvegardes.", "El juego sigue abierto. Ciérralo desde sus ajustes y luego importa las partidas.",
         "Il gioco è ancora aperto. Esci dalle sue impostazioni, poi importa i salvataggi.", "Het spel is nog open. Sluit het via de instellingen en importeer daarna.",
         "O jogo ainda está aberto. Sai dele nas definições e depois importa os jogos guardados."},
        {"Choose a zip made by Export saves. Its saves and settings replace the ones here; the replaced files are kept in the app's before-restore folder.",
         "Wähle ein ZIP von „Spielstände exportieren“. Seine Spielstände und Einstellungen ersetzen die hiesigen; die ersetzten Dateien bleiben im Ordner before-restore der App.",
         "Choisissez un zip fait par « Exporter les sauvegardes ». Ses sauvegardes et réglages remplacent ceux d'ici ; les fichiers remplacés restent dans le dossier before-restore de l'application.",
         "Elige un zip hecho con «Exportar las partidas». Sus partidas y ajustes sustituyen a los de aquí; los archivos sustituidos quedan en la carpeta before-restore de la aplicación.",
         "Scegli uno zip creato con «Esporta i salvataggi». I suoi salvataggi e impostazioni sostituiscono quelli presenti; i file sostituiti restano nella cartella before-restore dell'app.",
         "Kies een zip van ‘Opgeslagen spellen exporteren’. De inhoud vervangt wat hier staat; de vervangen bestanden blijven in de map before-restore van de app.",
         "Escolhe um zip feito por «Exportar os jogos guardados». Os seus jogos e definições substituem os daqui; os ficheiros substituídos ficam na pasta before-restore da aplicação."},
        {"Remove the game?", "Spiel entfernen?", "Retirer le jeu ?", "¿Quitar el juego?", "Rimuovere il gioco?", "Spel verwijderen?", "Remover o jogo?"},
        {"The app's copy of the game image and the build are taken off this device (about {0} MB). Your saves and settings are kept: choose the game image again to play on.",
         "Die Kopie des Spielabbilds und das gebaute Spiel werden von diesem Gerät entfernt (etwa {0} MB). Spielstände und Einstellungen bleiben: Wähle das Abbild erneut, um weiterzuspielen.",
         "La copie de l'image et le jeu construit sont retirés de cet appareil (environ {0} Mo). Vos sauvegardes et réglages restent : choisissez de nouveau l'image pour rejouer.",
         "Se quitan de este dispositivo la copia de la imagen y el juego preparado (unos {0} MB). Tus partidas y ajustes se conservan: elige de nuevo la imagen para seguir jugando.",
         "La copia dell'immagine e il gioco costruito vengono tolti da questo dispositivo (circa {0} MB). Salvataggi e impostazioni restano: scegli di nuovo l'immagine per giocare ancora.",
         "De kopie van de spelimage en het gebouwde spel gaan van dit apparaat (ongeveer {0} MB). Je opgeslagen spellen en instellingen blijven: kies de image opnieuw om verder te spelen.",
         "A cópia da imagem e o jogo construído são removidos deste dispositivo (cerca de {0} MB). Os teus jogos guardados e definições ficam: escolhe de novo a imagem para continuar."},
        {"Removing the game…", "Spiel wird entfernt …", "Retrait du jeu…", "Quitando el juego…", "Rimozione del gioco…", "Spel wordt verwijderd…", "A remover o jogo…"},
        {"This file isn't a GameCube disc image. A zip or 7z must be unpacked first.",
         "Diese Datei ist kein GameCube-Abbild. Ein zip oder 7z muss zuerst entpackt werden.",
         "Ce fichier n'est pas une image de disque GameCube. Un zip ou 7z doit d'abord être décompressé.",
         "Este archivo no es una imagen de disco de GameCube. Un zip o 7z debe descomprimirse antes.",
         "Questo file non è un'immagine di un disco GameCube. Uno zip o 7z va prima estratto.",
         "Dit bestand is geen GameCube-image. Pak een zip of 7z eerst uit.",
         "Este ficheiro não é uma imagem de disco GameCube. Um zip ou 7z tem de ser descomprimido primeiro."},
        {"This is another version of the game. Choose the USA (GM4E01) or European (GM4P01) one.",
         "Das ist eine andere Fassung des Spiels. Wähle die aus den USA (GM4E01) oder Europa (GM4P01).",
         "C'est une autre version du jeu. Choisissez l'américaine (GM4E01) ou l'européenne (GM4P01).",
         "Es otra versión del juego. Elige la de EE. UU. (GM4E01) o la europea (GM4P01).",
         "È un'altra versione del gioco. Scegli quella USA (GM4E01) o europea (GM4P01).",
         "Dit is een andere versie van het spel. Kies die van de VS (GM4E01) of Europa (GM4P01).",
         "É outra versão do jogo. Escolhe a dos EUA (GM4E01) ou a europeia (GM4P01)."},
        {"This is another game's image. Choose Mario Kart: Double Dash!!, USA or Europe.",
         "Das ist das Abbild eines anderen Spiels. Wähle Mario Kart: Double Dash!!, USA oder Europa.",
         "C'est l'image d'un autre jeu. Choisissez Mario Kart: Double Dash!!, USA ou Europe.",
         "Es la imagen de otro juego. Elige Mario Kart: Double Dash!!, EE. UU. o Europa.",
         "È l'immagine di un altro gioco. Scegli Mario Kart: Double Dash!!, USA o Europa.",
         "Dit is de image van een ander spel. Kies Mario Kart: Double Dash!!, VS of Europa.",
         "É a imagem de outro jogo. Escolhe Mario Kart: Double Dash!!, EUA ou Europa."},
        {"Game removed", "Spiel entfernt", "Jeu retiré", "Juego quitado", "Gioco rimosso", "Spel verwijderd", "Jogo removido"},
        {"Your saves and settings are kept.", "Deine Spielstände und Einstellungen bleiben.", "Vos sauvegardes et réglages sont conservés.", "Tus partidas y ajustes se conservan.", "Salvataggi e impostazioni sono conservati.", "Je opgeslagen spellen en instellingen blijven.", "Os teus jogos guardados e definições ficam."},
        {"Could not remove the game", "Das Spiel konnte nicht entfernt werden", "Impossible de retirer le jeu", "No se pudo quitar el juego", "Impossibile rimuovere il gioco", "Het spel kon niet worden verwijderd", "Não foi possível remover o jogo"},
        {"Starting the build…", "Bau beginnt …", "Début de la construction…", "Empezando la preparación…", "Inizio della costruzione…", "Bouwen begint…", "A iniciar a construção…"},
        {"Build stopped", "Bau angehalten", "Construction arrêtée", "Preparación detenida", "Costruzione fermata", "Bouwen gestopt", "Construção parada"},
        {"What is already compiled is kept: tap Build game to go on from there.", "Was schon übersetzt ist, bleibt: Tippe auf „Spiel bauen“, um dort weiterzumachen.",
         "Ce qui est déjà compilé est gardé : touchez « Construire le jeu » pour continuer.", "Lo ya compilado se conserva: toca «Preparar el juego» para continuar.",
         "Ciò che è già compilato resta: tocca «Costruisci il gioco» per continuare.", "Wat al gecompileerd is, blijft: tik op ‘Spel bouwen’ om verder te gaan.",
         "O que já foi compilado fica: toca em «Construir o jogo» para continuar."},
        {"Could not build the game", "Das Spiel konnte nicht gebaut werden", "Impossible de construire le jeu", "No se pudo preparar el juego", "Impossibile costruire il gioco", "Het spel kon niet worden gebouwd", "Não foi possível construir o jogo"},
        {"Copying your game image…", "Dein Spielabbild wird kopiert …", "Copie de l'image du jeu…", "Copiando la imagen del juego…", "Copia dell'immagine del gioco…", "Je spelimage wordt gekopieerd…", "A copiar a imagem do jogo…"},
        {"Copying your game image… {0} MB", "Dein Spielabbild wird kopiert … {0} MB", "Copie de l'image du jeu… {0} Mo", "Copiando la imagen del juego… {0} MB", "Copia dell'immagine del gioco… {0} MB", "Je spelimage wordt gekopieerd… {0} MB", "A copiar a imagem do jogo… {0} MB"},
        {"Copying your game image… {0} of {1} MB ({2}%)", "Dein Spielabbild wird kopiert … {0} von {1} MB ({2} %)", "Copie de l'image du jeu… {0} sur {1} Mo ({2} %)", "Copiando la imagen del juego… {0} de {1} MB ({2} %)", "Copia dell'immagine del gioco… {0} di {1} MB ({2}%)", "Je spelimage wordt gekopieerd… {0} van {1} MB ({2}%)", "A copiar a imagem do jogo… {0} de {1} MB ({2}%)"},
        {"Copy stopped", "Kopieren angehalten", "Copie arrêtée", "Copia detenida", "Copia fermata", "Kopiëren gestopt", "Cópia parada"},
        {"The game image that was here before, if any, is still in place.", "Ein Spielabbild, das vorher hier war, ist noch da.", "L'image du jeu qui était là avant, s'il y en avait une, est toujours en place.", "La imagen del juego que había antes, si la había, sigue en su sitio.", "L'immagine del gioco che c'era prima, se c'era, è ancora al suo posto.", "Een spelimage die hier al stond, staat er nog.", "A imagem do jogo que já cá estava, se havia, continua no lugar."},
        {"Checking your game image…", "Dein Spielabbild wird geprüft …", "Vérification de l'image du jeu…", "Comprobando la imagen del juego…", "Controllo dell'immagine del gioco…", "Je spelimage wordt gecontroleerd…", "A verificar a imagem do jogo…"},
        {"Preparing compiler files…", "Compilerdateien werden vorbereitet …", "Préparation des fichiers du compilateur…", "Preparando los archivos del compilador…", "Preparazione dei file del compilatore…", "Compilerbestanden worden voorbereid…", "A preparar os ficheiros do compilador…"},
        {"Recompiling your game image…", "Dein Spielabbild wird neu übersetzt …", "Recompilation de l'image du jeu…", "Recompilando la imagen del juego…", "Ricompilazione dell'immagine del gioco…", "Je spelimage wordt opnieuw gecompileerd…", "A recompilar a imagem do jogo…"},
        {"Linking the game runtime…", "Das Spiel wird zusammengefügt …", "Assemblage du jeu…", "Enlazando el juego…", "Collegamento del gioco…", "Het spel wordt samengevoegd…", "A ligar o jogo…"},
        {"Compiling the game: {0} of {1} files…", "Spiel wird übersetzt: {0} von {1} Dateien …", "Compilation du jeu : {0} fichiers sur {1}…", "Compilando el juego: {0} de {1} archivos…", "Compilazione del gioco: {0} file su {1}…", "Spel wordt gecompileerd: {0} van {1} bestanden…", "A compilar o jogo: {0} de {1} ficheiros…"},
        {"Compiling the game: {0} of {1} files, {2} at a time…", "Spiel wird übersetzt: {0} von {1} Dateien, {2} gleichzeitig …", "Compilation du jeu : {0} fichiers sur {1}, {2} à la fois…", "Compilando el juego: {0} de {1} archivos, {2} a la vez…", "Compilazione del gioco: {0} file su {1}, {2} alla volta…", "Spel wordt gecompileerd: {0} van {1} bestanden, {2} tegelijk…", "A compilar o jogo: {0} de {1} ficheiros, {2} de cada vez…"},
        {"Compiling the game: {0} of {1} files ({2} kept from last time)…", "Spiel wird übersetzt: {0} von {1} Dateien ({2} vom letzten Mal) …", "Compilation du jeu : {0} fichiers sur {1} ({2} gardés de la dernière fois)…", "Compilando el juego: {0} de {1} archivos ({2} de la vez anterior)…", "Compilazione del gioco: {0} file su {1} ({2} dalla volta precedente)…", "Spel wordt gecompileerd: {0} van {1} bestanden ({2} van de vorige keer)…", "A compilar o jogo: {0} de {1} ficheiros ({2} da última vez)…"},
        {"Compiling the game: {0} of {1} files ({2} kept from last time), {3} at a time…", "Spiel wird übersetzt: {0} von {1} Dateien ({2} vom letzten Mal), {3} gleichzeitig …", "Compilation du jeu : {0} fichiers sur {1} ({2} gardés de la dernière fois), {3} à la fois…", "Compilando el juego: {0} de {1} archivos ({2} de la vez anterior), {3} a la vez…", "Compilazione del gioco: {0} file su {1} ({2} dalla volta precedente), {3} alla volta…", "Spel wordt gecompileerd: {0} van {1} bestanden ({2} van de vorige keer), {3} tegelijk…", "A compilar o jogo: {0} de {1} ficheiros ({2} da última vez), {3} de cada vez…"},
        {"Could not copy the game image", "Das Spielabbild konnte nicht kopiert werden", "Impossible de copier l'image du jeu", "No se pudo copiar la imagen del juego", "Impossibile copiare l'immagine del gioco", "De spelimage kon niet worden gekopieerd", "Não foi possível copiar a imagem do jogo"},
        {"Exporting your saves…", "Deine Spielstände werden exportiert …", "Exportation des sauvegardes…", "Exportando tus partidas…", "Esportazione dei salvataggi…", "Je opgeslagen spellen worden geëxporteerd…", "A exportar os jogos guardados…"},
        {"Importing your saves…", "Deine Spielstände werden importiert …", "Importation des sauvegardes…", "Importando tus partidas…", "Importazione dei salvataggi…", "Je opgeslagen spellen worden geïmporteerd…", "A importar os jogos guardados…"},
        {"Saving the troubleshooting log…", "Fehlerprotokoll wird gespeichert …", "Enregistrement du journal de dépannage…", "Guardando el registro de problemas…", "Salvataggio del registro dei problemi…", "Probleemlogboek wordt opgeslagen…", "A guardar o registo de problemas…"},
        {"No saves yet", "Noch keine Spielstände", "Pas encore de sauvegarde", "Aún no hay partidas", "Ancora nessun salvataggio", "Nog geen opgeslagen spellen", "Ainda não há jogos guardados"},
        {"The game hasn't saved anything yet: play it first.", "Das Spiel hat noch nichts gespeichert: Spiel es zuerst.", "Le jeu n'a encore rien sauvegardé : jouez d'abord.", "El juego aún no ha guardado nada: juega primero.", "Il gioco non ha ancora salvato nulla: prima gioca.", "Het spel heeft nog niets opgeslagen: speel het eerst.", "O jogo ainda não guardou nada: joga primeiro."},
        {"Saves exported", "Spielstände exportiert", "Sauvegardes exportées", "Partidas exportadas", "Salvataggi esportati", "Opgeslagen spellen geëxporteerd", "Jogos guardados exportados"},
        {"{0} files saved in the zip: the memory cards (.gci, which Dolphin reads too), previous saves and settings.",
         "{0} Dateien im ZIP: die Speicherkarten (.gci, die auch Dolphin liest), frühere Spielstände und Einstellungen.",
         "{0} fichiers dans le zip : les cartes mémoire (.gci, que Dolphin lit aussi), les sauvegardes précédentes et les réglages.",
         "{0} archivos en el zip: las tarjetas de memoria (.gci, que Dolphin también lee), partidas anteriores y ajustes.",
         "{0} file nello zip: le memory card (.gci, lette anche da Dolphin), i salvataggi precedenti e le impostazioni.",
         "{0} bestanden in de zip: de geheugenkaarten (.gci, die Dolphin ook leest), eerdere spellen en instellingen.",
         "{0} ficheiros no zip: os cartões de memória (.gci, que o Dolphin também lê), jogos anteriores e definições."},
        {"Saves imported", "Spielstände importiert", "Sauvegardes importées", "Partidas importadas", "Salvataggi importati", "Opgeslagen spellen geïmporteerd", "Jogos guardados importados"},
        {"{0} files restored. The game uses them the next time you play.", "{0} Dateien zurückgespielt. Das Spiel verwendet sie beim nächsten Mal.", "{0} fichiers restaurés. Le jeu les utilisera la prochaine fois.", "{0} archivos restaurados. El juego los usará la próxima vez.", "{0} file ripristinati. Il gioco li userà alla prossima partita.", "{0} bestanden teruggezet. Het spel gebruikt ze de volgende keer.", "{0} ficheiros repostos. O jogo usa-os da próxima vez."},
        {"Could not export the saves", "Die Spielstände konnten nicht exportiert werden", "Impossible d'exporter les sauvegardes", "No se pudieron exportar las partidas", "Impossibile esportare i salvataggi", "De opgeslagen spellen konden niet worden geëxporteerd", "Não foi possível exportar os jogos guardados"},
        {"Could not import the saves", "Die Spielstände konnten nicht importiert werden", "Impossible d'importer les sauvegardes", "No se pudieron importar las partidas", "Impossibile importare i salvataggi", "De opgeslagen spellen konden niet worden geïmporteerd", "Não foi possível importar os jogos guardados"},
        {"Could not save the troubleshooting log", "Das Fehlerprotokoll konnte nicht gespeichert werden", "Impossible d'enregistrer le journal de dépannage", "No se pudo guardar el registro de problemas", "Impossibile salvare il registro dei problemi", "Het probleemlogboek kon niet worden opgeslagen", "Não foi possível guardar o registo de problemas"},
        {"No file screen", "Keine Dateiauswahl", "Pas d'écran de fichiers", "No hay pantalla de archivos", "Nessuna schermata dei file", "Geen bestandsscherm", "Sem ecrã de ficheiros"},
        {"This device has no app to choose or save files with. Turn on or install Android's Files app, then try again.",
         "Dieses Gerät hat keine App zum Wählen oder Speichern von Dateien. Aktiviere oder installiere Androids Dateien-App und versuche es erneut.",
         "Cet appareil n'a aucune application pour choisir ou enregistrer des fichiers. Activez ou installez l'application Fichiers d'Android, puis réessayez.",
         "Este dispositivo no tiene una aplicación para elegir o guardar archivos. Activa o instala la aplicación Archivos de Android e inténtalo de nuevo.",
         "Questo dispositivo non ha un'app per scegliere o salvare file. Attiva o installa l'app File di Android e riprova.",
         "Dit apparaat heeft geen app om bestanden te kiezen of op te slaan. Zet de app Bestanden van Android aan of installeer die en probeer het opnieuw.",
         "Este dispositivo não tem uma aplicação para escolher ou guardar ficheiros. Ativa ou instala a aplicação Ficheiros do Android e tenta de novo."},
        {"The game stopped", "Das Spiel wurde beendet", "Le jeu s'est arrêté", "El juego se detuvo", "Il gioco si è fermato", "Het spel is gestopt", "O jogo parou"},
        {"The game stopped answering, so it was closed. If it happens again, save the troubleshooting log and send it with your report.",
         "Das Spiel reagierte nicht mehr und wurde geschlossen. Passiert es wieder, speichere das Fehlerprotokoll und schick es mit deiner Meldung.",
         "Le jeu ne répondait plus et a été fermé. Si cela se reproduit, enregistrez le journal de dépannage et joignez-le à votre signalement.",
         "El juego dejó de responder y se cerró. Si vuelve a pasar, guarda el registro de problemas y envíalo con tu informe.",
         "Il gioco non rispondeva più ed è stato chiuso. Se succede ancora, salva il registro dei problemi e invialo con la segnalazione.",
         "Het spel reageerde niet meer en is gesloten. Gebeurt het weer, sla dan het probleemlogboek op en stuur het mee met je melding.",
         "O jogo deixou de responder e foi fechado. Se voltar a acontecer, guarda o registo de problemas e envia-o com o teu relato."},
        {"Android closed the game because this device ran short of memory. Close your other apps, or set a lower render resolution in the game's settings, then play again.",
         "Android hat das Spiel geschlossen, weil der Speicher knapp wurde. Schließe andere Apps oder wähle in den Einstellungen des Spiels eine kleinere Renderauflösung und spiele weiter.",
         "Android a fermé le jeu car la mémoire manquait. Fermez vos autres applications ou choisissez une résolution de rendu plus basse dans les réglages du jeu, puis rejouez.",
         "Android cerró el juego porque faltaba memoria. Cierra otras aplicaciones o elige una resolución de renderizado menor en los ajustes del juego y vuelve a jugar.",
         "Android ha chiuso il gioco perché la memoria scarseggiava. Chiudi le altre app o scegli una risoluzione di rendering più bassa nelle impostazioni del gioco, poi rigioca.",
         "Android sloot het spel omdat het geheugen opraakte. Sluit andere apps of kies een lagere renderresolutie in de instellingen van het spel en speel weer.",
         "O Android fechou o jogo por falta de memória. Fecha outras aplicações ou escolhe uma resolução de renderização mais baixa nas definições do jogo e joga de novo."},
        {"The game stopped because of an error. Save the troubleshooting log before you play again, and send it with your report.",
         "Das Spiel wurde wegen eines Fehlers beendet. Speichere das Fehlerprotokoll, bevor du weiterspielst, und schick es mit deiner Meldung.",
         "Le jeu s'est arrêté à cause d'une erreur. Enregistrez le journal de dépannage avant de rejouer et joignez-le à votre signalement.",
         "El juego se detuvo por un error. Guarda el registro de problemas antes de volver a jugar y envíalo con tu informe.",
         "Il gioco si è fermato per un errore. Salva il registro dei problemi prima di rigiocare e invialo con la segnalazione.",
         "Het spel stopte door een fout. Sla het probleemlogboek op voordat je weer speelt en stuur het mee met je melding.",
         "O jogo parou devido a um erro. Guarda o registo de problemas antes de voltares a jogar e envia-o com o teu relato."},
        {"This phone ran out of storage space. Free some space, then try again.", "Der Speicherplatz dieses Telefons ist voll. Schaffe Platz und versuche es erneut.", "Ce téléphone n'a plus de place. Libérez de l'espace, puis réessayez.", "Este teléfono se quedó sin espacio. Libera espacio e inténtalo de nuevo.", "Lo spazio su questo telefono è finito. Libera spazio e riprova.", "De opslag van deze telefoon is vol. Maak ruimte vrij en probeer het opnieuw.", "O armazenamento deste telemóvel acabou. Liberta espaço e tenta de novo."},
        {"Copying this image needs about {0} MB of free storage; this phone has {1} MB free. Free some space, then choose the image again.",
         "Das Kopieren dieses Abbilds braucht etwa {0} MB freien Speicher; dieses Telefon hat {1} MB frei. Schaffe Platz und wähle das Abbild erneut.",
         "La copie de cette image demande environ {0} Mo libres ; ce téléphone en a {1}. Libérez de l'espace, puis choisissez de nouveau l'image.",
         "Copiar esta imagen necesita unos {0} MB libres; este teléfono tiene {1} MB. Libera espacio y elige de nuevo la imagen.",
         "Per copiare questa immagine servono circa {0} MB liberi; questo telefono ne ha {1}. Libera spazio e scegli di nuovo l'immagine.",
         "Het kopiëren van deze image vraagt ongeveer {0} MB vrije opslag; deze telefoon heeft {1} MB vrij. Maak ruimte vrij en kies de image opnieuw.",
         "Copiar esta imagem precisa de cerca de {0} MB livres; este telemóvel tem {1} MB. Liberta espaço e escolhe de novo a imagem."},
        {"Building the game needs about {0} MB of free storage; this phone has {1} MB free. Free some space, then tap Build game again.",
         "Das Bauen des Spiels braucht etwa {0} MB freien Speicher; dieses Telefon hat {1} MB frei. Schaffe Platz und tippe erneut auf „Spiel bauen“.",
         "La construction du jeu demande environ {0} Mo libres ; ce téléphone en a {1}. Libérez de l'espace, puis touchez de nouveau « Construire le jeu ».",
         "Preparar el juego necesita unos {0} MB libres; este teléfono tiene {1} MB. Libera espacio y toca de nuevo «Preparar el juego».",
         "Per costruire il gioco servono circa {0} MB liberi; questo telefono ne ha {1}. Libera spazio e tocca di nuovo «Costruisci il gioco».",
         "Het bouwen van het spel vraagt ongeveer {0} MB vrije opslag; deze telefoon heeft {1} MB vrij. Maak ruimte vrij en tik opnieuw op ‘Spel bouwen’.",
         "Construir o jogo precisa de cerca de {0} MB livres; este telemóvel tem {1} MB. Liberta espaço e toca de novo em «Construir o jogo»."},
        {"This phone has no Vulkan driver; the game needs Vulkan 1.3.", "Dieses Telefon hat keinen Vulkan-Treiber; das Spiel braucht Vulkan 1.3.", "Ce téléphone n'a pas de pilote Vulkan ; le jeu demande Vulkan 1.3.", "Este teléfono no tiene controlador Vulkan; el juego necesita Vulkan 1.3.", "Questo telefono non ha un driver Vulkan; il gioco richiede Vulkan 1.3.", "Deze telefoon heeft geen Vulkan-stuurprogramma; het spel heeft Vulkan 1.3 nodig.", "Este telemóvel não tem controlador Vulkan; o jogo precisa do Vulkan 1.3."},
        {"This phone's graphics driver offers Vulkan {0}; the game needs Vulkan 1.3. A system update may bring a newer driver.",
         "Der Grafiktreiber dieses Telefons bietet Vulkan {0}; das Spiel braucht Vulkan 1.3. Ein Systemupdate bringt vielleicht einen neueren Treiber.",
         "Le pilote graphique de ce téléphone offre Vulkan {0} ; le jeu demande Vulkan 1.3. Une mise à jour du système peut apporter un pilote plus récent.",
         "El controlador gráfico de este teléfono ofrece Vulkan {0}; el juego necesita Vulkan 1.3. Una actualización del sistema puede traer uno más nuevo.",
         "Il driver grafico di questo telefono offre Vulkan {0}; il gioco richiede Vulkan 1.3. Un aggiornamento di sistema può portarne uno più recente.",
         "Het grafische stuurprogramma van deze telefoon biedt Vulkan {0}; het spel heeft Vulkan 1.3 nodig. Een systeemupdate brengt misschien een nieuwer.",
         "O controlador gráfico deste telemóvel oferece Vulkan {0}; o jogo precisa do Vulkan 1.3. Uma atualização do sistema pode trazer um mais recente."},
        {"Working…", "In Arbeit …", "En cours…", "Trabajando…", "In corso…", "Bezig…", "A trabalhar…"},
        {"Copying and building", "Kopieren und Bauen", "Copie et construction", "Copia y preparación", "Copia e costruzione", "Kopiëren en bouwen", "Cópia e construção"},
        {"Finished", "Fertig", "Terminé", "Terminado", "Finito", "Klaar", "Terminado"},
        {"The game is built: ready to play.", "Das Spiel ist gebaut: bereit zum Spielen.", "Le jeu est construit : prêt à jouer.", "El juego está preparado: listo para jugar.",
         "Il gioco è costruito: pronto per giocare.", "Het spel is gebouwd: klaar om te spelen.", "O jogo está construído: pronto a jogar."},
        {"The game image is copied. The game can be built now.", "Das Spielabbild ist kopiert. Das Spiel kann jetzt gebaut werden.", "L'image du jeu est copiée. Le jeu peut maintenant être construit.",
         "La imagen del juego está copiada. Ya se puede preparar el juego.", "L'immagine del gioco è copiata. Ora si può costruire il gioco.", "De spelimage is gekopieerd. Het spel kan nu worden gebouwd.",
         "A imagem do jogo está copiada. Já se pode construir o jogo."},
        {"The build stopped", "Der Bau wurde beendet", "La construction s'est arrêtée", "La preparación se detuvo", "La costruzione si è fermata", "Het bouwen is gestopt", "A construção parou"},
        {"The app was ended before the build was done: it was closed, or the phone restarted or ran short of memory. Tap Build game: what is already compiled is kept.",
         "Die App wurde beendet, bevor der Bau fertig war: Sie wurde geschlossen, oder das Telefon startete neu oder hatte zu wenig Speicher. Tippe auf „Spiel bauen“: Was schon kompiliert ist, bleibt erhalten.",
         "L'application s'est terminée avant la fin de la construction : elle a été fermée, ou le téléphone a redémarré ou manqué de mémoire. Touchez « Construire le jeu » : ce qui est déjà compilé est gardé.",
         "La aplicación terminó antes de acabar la preparación: se cerró, o el teléfono se reinició o se quedó sin memoria. Toca «Preparar el juego»: lo ya compilado se conserva.",
         "L'app è terminata prima della fine della costruzione: è stata chiusa, o il telefono si è riavviato o era a corto di memoria. Tocca «Costruisci il gioco»: ciò che è già compilato resta.",
         "De app is beëindigd voordat het bouwen klaar was: hij is gesloten, of de telefoon is herstart of had te weinig geheugen. Tik op ‘Spel bouwen’: wat al gecompileerd is, blijft bewaard.",
         "A aplicação terminou antes do fim da construção: foi fechada, ou o telemóvel reiniciou ou ficou sem memória. Toca em «Construir o jogo»: o que já está compilado mantém-se."},
        {"The copy stopped", "Das Kopieren wurde beendet", "La copie s'est arrêtée", "La copia se detuvo", "La copia si è fermata", "Het kopiëren is gestopt", "A cópia parou"},
        {"The app was ended before the game was copied: it was closed, or the phone restarted or ran short of memory. Choose the game again to copy it.",
         "Die App wurde beendet, bevor das Spiel kopiert war: Sie wurde geschlossen, oder das Telefon startete neu oder hatte zu wenig Speicher. Wähle das Spiel noch einmal, um es zu kopieren.",
         "L'application s'est terminée avant la fin de la copie : elle a été fermée, ou le téléphone a redémarré ou manqué de mémoire. Choisissez à nouveau le jeu pour le copier.",
         "La aplicación terminó antes de copiar el juego: se cerró, o el teléfono se reinició o se quedó sin memoria. Elige otra vez el juego para copiarlo.",
         "L'app è terminata prima di copiare il gioco: è stata chiusa, o il telefono si è riavviato o era a corto di memoria. Scegli di nuovo il gioco per copiarlo.",
         "De app is beëindigd voordat het spel gekopieerd was: hij is gesloten, of de telefoon is herstart of had te weinig geheugen. Kies het spel opnieuw om het te kopiëren.",
         "A aplicação terminou antes de copiar o jogo: foi fechada, ou o telemóvel reiniciou ou ficou sem memória. Escolhe outra vez o jogo para o copiar."},
        {"Playing Double Dash", "Double Dash spielen", "Jouer à Double Dash", "Jugar a Double Dash", "Giocare a Double Dash", "Double Dash spelen", "Jogar Double Dash"},
        {"Choose your own USA GM4E01 revision 0 image (ISO, GCM, CISO, GCZ, RVZ or WIA; the European GM4P01 revision 0 is taken too, experimental) and tap Build game. The app copies it, so it needs that much free space. The build takes a while; it goes on if you switch to another app (its notification shows how far it is), and if it is interrupted, Build game goes on from where it stopped.",
         "Wähle dein eigenes US-Abbild GM4E01 Revision 0 (ISO, GCM, CISO, GCZ, RVZ oder WIA; das europäische GM4P01 Revision 0 geht auch, experimentell) und tippe auf „Spiel bauen“. Die App kopiert es und braucht so viel freien Platz. Das Bauen dauert eine Weile; es läuft weiter, wenn du eine andere App öffnest (die Benachrichtigung zeigt den Stand), und nach einer Unterbrechung geht es dort weiter.",
         "Choisissez votre propre image américaine GM4E01 révision 0 (ISO, GCM, CISO, GCZ, RVZ ou WIA ; l'européenne GM4P01 révision 0 est acceptée aussi, à titre expérimental) et touchez « Construire le jeu ». L'application la copie : il faut autant de place libre. La construction prend un moment ; elle continue si vous changez d'application (la notification montre l'avancement) et reprend où elle s'est arrêtée.",
         "Elige tu propia imagen GM4E01 revisión 0 de EE. UU. (ISO, GCM, CISO, GCZ, RVZ o WIA; también se acepta la europea GM4P01 revisión 0, experimental) y toca «Preparar el juego». La aplicación la copia, así que necesita ese espacio libre. Tarda un rato; sigue aunque cambies de aplicación (la notificación muestra el avance) y, si se interrumpe, continúa donde se quedó.",
         "Scegli la tua immagine USA GM4E01 revisione 0 (ISO, GCM, CISO, GCZ, RVZ o WIA; va bene anche l'europea GM4P01 revisione 0, sperimentale) e tocca «Costruisci il gioco». L'app la copia, quindi serve altrettanto spazio libero. Ci vuole un po'; continua anche se passi a un'altra app (la notifica mostra a che punto è) e, se interrotta, riprende da dove si era fermata.",
         "Kies je eigen Amerikaanse image GM4E01 revisie 0 (ISO, GCM, CISO, GCZ, RVZ of WIA; de Europese GM4P01 revisie 0 mag ook, experimenteel) en tik op ‘Spel bouwen’. De app kopieert die en heeft dus zoveel vrije ruimte nodig. Het bouwen duurt even; het gaat door als je een andere app opent (de melding toont hoe ver het is) en gaat na een onderbreking verder waar het was.",
         "Escolhe a tua própria imagem GM4E01 revisão 0 dos EUA (ISO, GCM, CISO, GCZ, RVZ ou WIA; a europeia GM4P01 revisão 0 também é aceite, experimental) e toca em «Construir o jogo». A aplicação copia-a, por isso precisa desse espaço livre. Demora um pouco; continua se mudares de aplicação (a notificação mostra o progresso) e, se for interrompida, retoma onde parou."},
        {"Game image: choose your own USA GM4E01 revision 0 image (ISO, GCM, CISO, GCZ, RVZ or WIA; or the European GM4P01 revision 0, experimental), the same one used to create this app.",
         "Spielabbild: Wähle dein eigenes US-Abbild GM4E01 Revision 0 (ISO, GCM, CISO, GCZ, RVZ oder WIA; oder das europäische GM4P01 Revision 0, experimentell), dasselbe, mit dem diese App erstellt wurde.",
         "Image du jeu : choisissez votre propre image américaine GM4E01 révision 0 (ISO, GCM, CISO, GCZ, RVZ ou WIA ; ou l'européenne GM4P01 révision 0, à titre expérimental), celle qui a servi à créer cette application.",
         "Imagen del juego: elige tu propia imagen GM4E01 revisión 0 de EE. UU. (ISO, GCM, CISO, GCZ, RVZ o WIA; o la europea GM4P01 revisión 0, experimental), la misma con la que se creó esta aplicación.",
         "Immagine del gioco: scegli la tua immagine USA GM4E01 revisione 0 (ISO, GCM, CISO, GCZ, RVZ o WIA; o l'europea GM4P01 revisione 0, sperimentale), la stessa usata per creare questa app.",
         "Spelimage: kies je eigen Amerikaanse image GM4E01 revisie 0 (ISO, GCM, CISO, GCZ, RVZ of WIA; of de Europese GM4P01 revisie 0, experimenteel), dezelfde als waarmee deze app is gemaakt.",
         "Imagem do jogo: escolhe a tua própria imagem GM4E01 revisão 0 dos EUA (ISO, GCM, CISO, GCZ, RVZ ou WIA; ou a europeia GM4P01 revisão 0, experimental), a mesma usada para criar esta aplicação."},
        {"Touch driving accelerates automatically. Hold B during the countdown to release the accelerator, then let go at your boost timing. B also brakes. Drift handles drifting; Item uses an item; Swap switches characters.",
         "Beim Fahren mit Touch wird automatisch Gas gegeben. Halte B beim Countdown, um das Gas wegzunehmen, und lass im richtigen Moment für den Startboost los. B bremst auch. Drift driftet, Item setzt ein Item ein, Swap tauscht die Fahrer.",
         "Au toucher, l'accélération est automatique. Maintenez B pendant le compte à rebours pour lâcher l'accélérateur, puis relâchez au bon moment pour le départ canon. B freine aussi. Drift dérape, Item utilise un objet, Swap échange les personnages.",
         "Con los controles táctiles se acelera solo. Mantén B en la cuenta atrás para soltar el acelerador y suéltalo en el momento del turbo. B también frena. Drift derrapa, Item usa un objeto y Swap cambia de personaje.",
         "Con il touch si accelera da soli. Tieni B durante il conto alla rovescia per lasciare l'acceleratore, poi rilascia al momento giusto per lo scatto. B frena anche. Drift derapa, Item usa un oggetto, Swap scambia i personaggi.",
         "Met aanraken wordt er vanzelf gas gegeven. Houd B vast tijdens het aftellen om het gas los te laten en laat los op het moment van je startboost. B remt ook. Drift drift, Item gebruikt een voorwerp, Swap wisselt van personage.",
         "Com os controlos táteis acelera-se automaticamente. Mantém B na contagem para largar o acelerador e solta no momento do arranque turbo. B também trava. Drift derrapa, Item usa um objeto e Swap troca de personagem."},
        {"In game menus, steer to choose and tap Confirm; B goes back. Tap Settings in-game for the touch-operated settings menu.",
         "In den Menüs des Spiels wählst du mit dem Stick und tippst auf Confirm; B geht zurück. „Einstellungen“ im Spiel öffnet das Einstellungsmenü.",
         "Dans les menus du jeu, choisissez avec le stick et touchez Confirm ; B revient en arrière. « Réglages » ouvre le menu des réglages.",
         "En los menús del juego, elige con el stick y toca Confirm; B vuelve atrás. «Ajustes» abre el menú de ajustes.",
         "Nei menu del gioco scegli con lo stick e tocca Confirm; B torna indietro. «Impostazioni» apre il menu delle impostazioni.",
         "In de menu's van het spel kies je met de stick en tik je op Confirm; B gaat terug. ‘Instellingen’ opent het instellingenmenu.",
         "Nos menus do jogo, escolhe com o stick e toca em Confirm; B volta atrás. «Definições» abre o menu de definições."},
        {"With a controller in use the touch controls step aside until you touch the screen again; they can also be switched off altogether. Settings stays available either way.",
         "Mit einem Controller verschwindet die Touch-Steuerung, bis du den Bildschirm wieder berührst; sie lässt sich auch ganz abschalten. „Einstellungen“ bleibt immer da.",
         "Avec une manette, les commandes tactiles s'effacent jusqu'au prochain toucher ; on peut aussi les désactiver. « Réglages » reste toujours là.",
         "Con un mando, los controles táctiles desaparecen hasta que vuelvas a tocar la pantalla; también se pueden desactivar. «Ajustes» sigue ahí siempre.",
         "Con un controller i comandi touch spariscono finché non tocchi di nuovo lo schermo; si possono anche disattivare. «Impostazioni» resta sempre.",
         "Met een controller verdwijnt de aanraakbesturing tot je het scherm weer aanraakt; je kunt die ook helemaal uitzetten. ‘Instellingen’ blijft er altijd.",
         "Com um comando, os controlos táteis desaparecem até voltares a tocar no ecrã; também se podem desligar. «Definições» fica sempre disponível."},
        {"Back opens the settings menu (Quit the game is there). The game's reset and restoring a save close the game for a moment and open it again.",
         "„Zurück“ öffnet das Einstellungsmenü (dort lässt sich das Spiel beenden). Der Reset des Spiels und das Zurückspielen eines Spielstands schließen das Spiel kurz und öffnen es wieder.",
         "Retour ouvre le menu des réglages (on y quitte le jeu). La réinitialisation du jeu et la restauration d'une sauvegarde ferment le jeu un instant, puis le rouvrent.",
         "Atrás abre el menú de ajustes (ahí se sale del juego). El reinicio del juego y restaurar una partida cierran el juego un momento y lo abren de nuevo.",
         "Indietro apre il menu delle impostazioni (da lì si esce dal gioco). Il reset del gioco e il ripristino di un salvataggio chiudono il gioco un attimo e lo riaprono.",
         "Terug opent het instellingenmenu (daar sluit je het spel). De reset van het spel en het terugzetten van een opgeslagen spel sluiten het spel even en openen het weer.",
         "Retroceder abre o menu de definições (é lá que se sai do jogo). O reset do jogo e a reposição de um jogo guardado fecham o jogo por um momento e voltam a abri-lo."},
    };

    private static final class Line {
        final Pattern pattern;
        final String text;
        Line(Pattern pattern, String text) { this.pattern = pattern; this.text = text; }
    }
    private static final Pattern PLACE = Pattern.compile("\\{(\\d)\\}");
    private static String learnt = "";
    private static Map<String, String> whole = new HashMap<>();
    private static List<Line> filled = new ArrayList<>();

    static String text(String english) { return in(english, Locale.getDefault().getLanguage()); }

    static synchronized String in(String english, String language) {
        if (english == null) return null;
        if (!learnt.equals(language)) learn(language);
        String said = whole.get(english);
        if (said != null) return said;
        for (Line line : filled) {
            Matcher m = line.pattern.matcher(english);
            if (!m.matches()) continue;
            StringBuilder out = new StringBuilder();
            int from = 0;
            for (Matcher place = PLACE.matcher(line.text); place.find(); from = place.end())
                out.append(line.text, from, place.start()).append(m.group("p" + place.group(1)));
            return out.append(line.text.substring(from)).toString();
        }
        return more == null ? english : more.apply(english, language);
    }
    static BinaryOperator<String> more;  // (text, language): what the table hasn't (Phrases)

    private static void learn(String language) {
        whole = new HashMap<>();
        filled = new ArrayList<>();
        learnt = language;
        for (int i = 1; i < LANGUAGES.length; ++i) {
            if (!LANGUAGES[i].equals(language)) continue;
            for (String[] row : TEXTS) {
                Matcher place = PLACE.matcher(row[0]);
                StringBuilder pattern = new StringBuilder();
                int from = 0;
                for (; place.find(); from = place.end())
                    pattern.append(Pattern.quote(row[0].substring(from, place.start()))).append("(?<p").append(place.group(1)).append(">[0-9.]+)");
                if (from == 0) whole.put(row[0], row[i]);
                else filled.add(new Line(Pattern.compile(pattern + Pattern.quote(row[0].substring(from))), row[i]));
            }
        }
    }
}
