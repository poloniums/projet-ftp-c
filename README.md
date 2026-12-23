# projet-ftp-c

## Client

### Utilisation

    ./client -s HOTE [-P PORT] [-p MOT_DE_PASSE] [options] [elements...]

| Option | Effet |
|---|---|
| `-s, --server` | adresse du serveur (obligatoire) |
| `-P, --port` | port (2121 par défaut) |
| `-p, --password` | mot de passe (demandé sans écho si absent) |
| `-f, --source` | fichier concerné, ou dossier de destination avec `-d` |
| `-u, --upload` | envoyer des fichiers |
| `-d, --download` | télécharger des fichiers |
| `-r, --remove` | supprimer sur le serveur |
| `-i, --interactive` | interface ncurses (mode par défaut) |
| `-z, --compress` | compression (voir « Limites ») |

Exemples :

    ./client -s 127.0.0.1 -p mdp -u fichier.txt
    ./client -s 127.0.0.1 -p mdp -d -f ./dest fichier.txt
    ./client -s 127.0.0.1 -p mdp -r fichier.txt
    ./client -s 127.0.0.1 -p mdp

### Interface interactive (ncurses)

Deux panneaux : fichiers locaux et fichiers du serveur (80x24 minimum).

| Touche | Action |
|---|---|
| ↑ ↓, PgUp, PgDn, Home, End | se déplacer |
| Tab | changer de panneau |
| Entrée | ouvrir un dossier |
| Retour arrière, ← | dossier parent |
| Q ou Ctrl+C | quitter |

### Codes de retour (mode batch)

| Code | Signification |
|---|---|
| 0 | succès |
| 1 | erreur d'usage |
| 2 | connexion ou authentification impossible |
| 3 | élément refusé ou introuvable |
| 4 | fonctionnalité non supportée |
| 5 | transfert interrompu |

### Limites actuelles

- `-z` (compression) et le transfert de dossiers ne sont pas encore
  utilisables côté client : le serveur refuse pour l'instant tout flag
  de requête non nul. Prévu après les vacances.
- Les actions de transfert depuis le menu (U/D/Z/R) et l'animation
  Mario/Sonic dans l'interface ne sont pas encore reliées.
- Le mot de passe est envoyé en clair sur le réseau (voir le retour
  d'expérience).

### Valgrind

Mode batch (`-u`, `-d`, `-r`) : 0 erreur, aucun bloc non libéré.
Mode interactif : 0 octet « definitely lost » et « indirectly lost ». Les
blocs « possibly lost » et « still reachable » viennent de ncurses
(`libtinfo`) et ne sont pas des fuites du programme.

## Serveur

### Compilation

    make fclean && make STRICT=1

Compilation sans warning avec `-Wall -Wextra -Werror -std=c11`.

### Utilisation

    ./server -P PORT -r RACINE -p MOT_DE_PASSE [options]

| Option | Effet |
|---|---|
| `-h, --help` | afficher l'aide et quitter |
| `-P, --port` | port d'écoute (2121 par défaut) |
| `-r, --root` | dossier racine partagé par le serveur |
| `-p, --password` | mot de passe requis pour l'authentification |
| `-m, --multi` | accepté (multi-clients prévu dans la version finale) |

Exemple :

    ./server -P 2121 -r /tmp/ftp_test -p mdp

### Codes de retour

| Code | Signification |
|---|---|
| 0 | arrêt normal (aide ou interruption propre) |
| 1 | erreur d'usage, de configuration ou d'exécution réseau |

### Limites actuelles

- La compression (`-z`) et le transfert de dossiers ne sont pas encore pris en charge : le serveur refuse actuellement tout flag de requête non nul.
- Le mot de passe est transmis en clair sur le réseau.

### Valgrind

Tests effectués avec le serveur lancé sous Valgrind contre le client (`-u`, `-d`, `-r`, mode interactif et cas d'erreur) :

    valgrind --leak-check=full --show-leak-kinds=all --track-origins=yes ./server -P 2121 -r /tmp/ftp_test -p mdp

Résultat : **0 erreur**, aucun bloc non libéré (`7 allocs, 7 frees, 5,662 bytes allocated`, `All heap blocks were freed -- no leaks are possible`, `ERROR SUMMARY: 0 errors from 0 contexts`).