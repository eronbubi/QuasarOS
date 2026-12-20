// QuasarOS - emoji picker: search (English and German words), categories, recently used, and the
// chosen emoji is typed into the app that was in front (SendInput with Unicode characters).
#include "layer.h"
#include "emoji.h"
#include "appwin.h"
#include "apps.h"
#include "shell.h"
#include "qapps.h"
#include <sstream>
#include <map>

namespace q::emoji {

struct E { const wchar_t* ch; const wchar_t* words; int cat; };

// 0 smileys, 1 people, 2 animals & nature, 3 food, 4 activities, 5 travel, 6 objects, 7 symbols, 8 flags
static const E kList[] = {
    {L"\U0001F600", L"grinning grinsen happy froh", 0}, {L"\U0001F603", L"smiley smile laecheln lächeln", 0}, {L"\U0001F604", L"smile lachen happy", 0},
    {L"\U0001F601", L"grin beaming grinsen", 0}, {L"\U0001F606", L"laughing lachen", 0}, {L"\U0001F605", L"sweat smile schwitzen", 0},
    {L"\U0001F923", L"rofl rolling lachen", 0}, {L"\U0001F602", L"joy tears lachen tränen traenen", 0}, {L"\U0001F642", L"slight smile", 0},
    {L"\U0001F643", L"upside down kopfueber kopfüber", 0}, {L"\U0001F609", L"wink zwinkern", 0}, {L"\U0001F60A", L"blush smile erroeten", 0},
    {L"\U0001F607", L"innocent halo engel", 0}, {L"\U0001F970", L"hearts love verliebt liebe", 0}, {L"\U0001F60D", L"heart eyes verliebt", 0},
    {L"\U0001F929", L"star struck stars sterne", 0}, {L"\U0001F618", L"kiss kuss", 0}, {L"\U0001F617", L"kissing kuss", 0},
    {L"\U0001F60B", L"yum lecker tongue", 0}, {L"\U0001F61B", L"tongue zunge", 0}, {L"\U0001F61C", L"wink tongue zunge", 0},
    {L"\U0001F92A", L"zany crazy verrueckt verrückt", 0}, {L"\U0001F911", L"money geld", 0}, {L"\U0001F917", L"hug umarmen", 0},
    {L"\U0001F92D", L"hand mouth oops", 0}, {L"\U0001F92B", L"shush psst leise", 0}, {L"\U0001F914", L"thinking denken hmm", 0},
    {L"\U0001F910", L"zipper mund", 0}, {L"\U0001F928", L"raised eyebrow skeptisch", 0}, {L"\U0001F610", L"neutral", 0},
    {L"\U0001F611", L"expressionless", 0}, {L"\U0001F636", L"no mouth", 0}, {L"\U0001F60F", L"smirk grinsen", 0},
    {L"\U0001F612", L"unamused genervt", 0}, {L"\U0001F644", L"eye roll augenrollen", 0}, {L"\U0001F62C", L"grimace", 0},
    {L"\U0001F60C", L"relieved erleichtert", 0}, {L"\U0001F614", L"pensive nachdenklich", 0}, {L"\U0001F62A", L"sleepy muede müde", 0},
    {L"\U0001F634", L"sleeping schlafen", 0}, {L"\U0001F637", L"mask maske krank", 0}, {L"\U0001F912", L"thermometer fieber krank", 0},
    {L"\U0001F922", L"nauseated uebel übel", 0}, {L"\U0001F92E", L"vomit kotzen", 0}, {L"\U0001F975", L"hot heiss heiß", 0},
    {L"\U0001F976", L"cold kalt", 0}, {L"\U0001F974", L"woozy", 0}, {L"\U0001F635", L"dizzy schwindlig", 0},
    {L"\U0001F92F", L"exploding head mind blown", 0}, {L"\U0001F920", L"cowboy", 0}, {L"\U0001F973", L"party feiern", 0},
    {L"\U0001F60E", L"cool sunglasses sonnenbrille", 0}, {L"\U0001F913", L"nerd", 0}, {L"\U0001F615", L"confused verwirrt", 0},
    {L"\U0001F61F", L"worried besorgt", 0}, {L"\U0001F641", L"frown traurig", 0}, {L"\U0001F62E", L"open mouth wow", 0},
    {L"\U0001F632", L"astonished erstaunt", 0}, {L"\U0001F633", L"flushed rot", 0}, {L"\U0001F97A", L"pleading bitte", 0},
    {L"\U0001F626", L"frowning", 0}, {L"\U0001F628", L"fearful angst", 0}, {L"\U0001F630", L"anxious", 0},
    {L"\U0001F622", L"cry weinen traurig", 0}, {L"\U0001F62D", L"sob heulen weinen", 0}, {L"\U0001F631", L"scream schreien", 0},
    {L"\U0001F616", L"confounded", 0}, {L"\U0001F623", L"persevere", 0}, {L"\U0001F61E", L"disappointed enttaeuscht enttäuscht", 0},
    {L"\U0001F613", L"downcast sweat", 0}, {L"\U0001F629", L"weary", 0}, {L"\U0001F62B", L"tired muede müde", 0},
    {L"\U0001F971", L"yawn gaehnen gähnen", 0}, {L"\U0001F624", L"triumph", 0}, {L"\U0001F621", L"pouting wuetend wütend", 0},
    {L"\U0001F620", L"angry wuetend wütend", 0}, {L"\U0001F92C", L"cursing fluchen", 0}, {L"\U0001F608", L"devil teufel", 0},
    {L"\U0001F480", L"skull totenkopf dead", 0}, {L"\U0001F4A9", L"poop", 0}, {L"\U0001F921", L"clown", 0},
    {L"\U0001F47B", L"ghost geist", 0}, {L"\U0001F47D", L"alien", 0}, {L"\U0001F916", L"robot roboter", 0},
    {L"\U0001F648", L"see no evil affe", 0}, {L"\U0001F649", L"hear no evil", 0}, {L"\U0001F64A", L"speak no evil", 0},
    {L"\u2764\uFE0F", L"heart herz liebe love red rot", 0}, {L"\U0001F9E1", L"orange heart herz", 0}, {L"\U0001F49B", L"yellow heart herz gelb", 0},
    {L"\U0001F49A", L"green heart herz gruen grün", 0}, {L"\U0001F499", L"blue heart herz blau", 0}, {L"\U0001F49C", L"purple heart herz lila", 0},
    {L"\U0001F5A4", L"black heart herz schwarz", 0}, {L"\U0001F90D", L"white heart herz weiss", 0}, {L"\U0001F494", L"broken heart herz gebrochen", 0},
    {L"\U0001F495", L"two hearts herzen", 0}, {L"\U0001F496", L"sparkling heart herz", 0}, {L"\U0001F4AF", L"hundred 100", 0},
    {L"\U0001F4A5", L"boom collision", 0}, {L"\U0001F4AB", L"dizzy star", 0}, {L"\U0001F4AC", L"speech bubble", 0}, {L"\U0001F4A4", L"zzz schlafen", 0},
    {L"\U0001F44B", L"wave winken hallo hi", 1}, {L"\U0001F91A", L"raised back hand", 1}, {L"\u270B", L"hand stop", 1},
    {L"\U0001F44C", L"ok hand", 1}, {L"\U0001F90C", L"pinched fingers", 1}, {L"\u270C\uFE0F", L"victory peace", 1},
    {L"\U0001F91E", L"crossed fingers daumen druecken drücken", 1}, {L"\U0001F91F", L"love you", 1}, {L"\U0001F918", L"rock horns", 1},
    {L"\U0001F919", L"call me", 1}, {L"\U0001F448", L"point left links", 1}, {L"\U0001F449", L"point right rechts", 1},
    {L"\U0001F446", L"point up oben", 1}, {L"\U0001F447", L"point down unten", 1}, {L"\u261D\uFE0F", L"index up", 1},
    {L"\U0001F44D", L"thumbs up daumen hoch like gut", 1}, {L"\U0001F44E", L"thumbs down daumen runter", 1}, {L"\u270A", L"fist faust", 1},
    {L"\U0001F44A", L"punch faust", 1}, {L"\U0001F44F", L"clap klatschen applaus", 1}, {L"\U0001F64C", L"raising hands hurra", 1},
    {L"\U0001F450", L"open hands", 1}, {L"\U0001F932", L"palms up", 1}, {L"\U0001F91D", L"handshake handschlag deal", 1},
    {L"\U0001F64F", L"pray folded hands danke bitte", 1}, {L"\u270D\uFE0F", L"writing schreiben", 1}, {L"\U0001F4AA", L"muscle muskel stark", 1},
    {L"\U0001F9E0", L"brain gehirn", 1}, {L"\U0001F440", L"eyes augen", 1}, {L"\U0001F445", L"tongue zunge", 1}, {L"\U0001F444", L"mouth lippen", 1},
    {L"\U0001F476", L"baby", 1}, {L"\U0001F9D2", L"child kind", 1}, {L"\U0001F466", L"boy junge", 1}, {L"\U0001F467", L"girl maedchen mädchen", 1},
    {L"\U0001F9D1", L"person", 1}, {L"\U0001F468", L"man mann", 1}, {L"\U0001F469", L"woman frau", 1}, {L"\U0001F474", L"old man opa", 1},
    {L"\U0001F475", L"old woman oma", 1}, {L"\U0001F46E", L"police polizei", 1}, {L"\U0001F477", L"construction bau", 1},
    {L"\U0001F9D1\u200D\U0001F4BB", L"technologist programmer computer", 1}, {L"\U0001F9D1\u200D\U0001F373", L"cook koch", 1},
    {L"\U0001F9D1\u200D\U0001F393", L"student", 1}, {L"\U0001F385", L"santa weihnachtsmann", 1}, {L"\U0001F64B", L"raising hand melden", 1},
    {L"\U0001F937", L"shrug egal", 1}, {L"\U0001F926", L"facepalm", 1}, {L"\U0001F483", L"dancer tanzen", 1}, {L"\U0001F57A", L"man dancing tanzen", 1},
    {L"\U0001F6B6", L"walking gehen", 1}, {L"\U0001F3C3", L"running rennen laufen", 1}, {L"\U0001F46A", L"family familie", 1}, {L"\U0001F491", L"couple paar", 1},
    {L"\U0001F436", L"dog hund", 2}, {L"\U0001F431", L"cat katze", 2}, {L"\U0001F42D", L"mouse maus", 2}, {L"\U0001F439", L"hamster", 2},
    {L"\U0001F430", L"rabbit hase", 2}, {L"\U0001F98A", L"fox fuchs", 2}, {L"\U0001F43B", L"bear baer bär", 2}, {L"\U0001F43C", L"panda", 2},
    {L"\U0001F428", L"koala", 2}, {L"\U0001F42F", L"tiger", 2}, {L"\U0001F981", L"lion loewe löwe", 2}, {L"\U0001F42E", L"cow kuh", 2},
    {L"\U0001F437", L"pig schwein", 2}, {L"\U0001F438", L"frog frosch", 2}, {L"\U0001F435", L"monkey affe", 2}, {L"\U0001F414", L"chicken huhn", 2},
    {L"\U0001F427", L"penguin pinguin", 2}, {L"\U0001F426", L"bird vogel", 2}, {L"\U0001F986", L"duck ente", 2}, {L"\U0001F985", L"eagle adler", 2},
    {L"\U0001F989", L"owl eule", 2}, {L"\U0001F434", L"horse pferd", 2}, {L"\U0001F984", L"unicorn einhorn", 2}, {L"\U0001F41D", L"bee biene", 2},
    {L"\U0001F98B", L"butterfly schmetterling", 2}, {L"\U0001F40C", L"snail schnecke", 2}, {L"\U0001F41E", L"ladybug marienkaefer marienkäfer", 2},
    {L"\U0001F422", L"turtle schildkroete schildkröte", 2}, {L"\U0001F40D", L"snake schlange", 2}, {L"\U0001F996", L"t-rex dinosaurier", 2},
    {L"\U0001F419", L"octopus krake", 2}, {L"\U0001F420", L"fish fisch", 2}, {L"\U0001F42C", L"dolphin delfin", 2}, {L"\U0001F433", L"whale wal", 2},
    {L"\U0001F988", L"shark hai", 2}, {L"\U0001F490", L"bouquet blumenstrauss", 2}, {L"\U0001F338", L"cherry blossom bluete blüte", 2},
    {L"\U0001F339", L"rose", 2}, {L"\U0001F33B", L"sunflower sonnenblume", 2}, {L"\U0001F337", L"tulip tulpe", 2}, {L"\U0001F331", L"seedling pflanze", 2},
    {L"\U0001F332", L"evergreen tanne", 2}, {L"\U0001F333", L"tree baum", 2}, {L"\U0001F334", L"palm palme", 2}, {L"\U0001F335", L"cactus kaktus", 2},
    {L"\U0001F340", L"clover klee glueck glück", 2}, {L"\U0001F341", L"maple leaf blatt", 2}, {L"\U0001F344", L"mushroom pilz", 2},
    {L"\U0001F30D", L"earth erde welt", 2}, {L"\U0001F319", L"moon mond", 2}, {L"\u2B50", L"star stern", 2}, {L"\U0001F31F", L"glowing star stern", 2},
    {L"\u2728", L"sparkles funkeln", 2}, {L"\u26A1", L"lightning blitz", 2}, {L"\U0001F525", L"fire feuer lit", 2}, {L"\U0001F308", L"rainbow regenbogen", 2},
    {L"\u2600\uFE0F", L"sun sonne", 2}, {L"\u26C5", L"cloud sun wolke", 2}, {L"\u2601\uFE0F", L"cloud wolke", 2}, {L"\U0001F327\uFE0F", L"rain regen", 2},
    {L"\u2744\uFE0F", L"snowflake schnee", 2}, {L"\u2603\uFE0F", L"snowman schneemann", 2}, {L"\U0001F30A", L"wave welle meer", 2}, {L"\U0001F4A7", L"droplet tropfen", 2},
    {L"\U0001F34F", L"green apple apfel", 3}, {L"\U0001F34E", L"apple apfel", 3}, {L"\U0001F350", L"pear birne", 3}, {L"\U0001F34A", L"orange", 3},
    {L"\U0001F34B", L"lemon zitrone", 3}, {L"\U0001F34C", L"banana banane", 3}, {L"\U0001F349", L"watermelon wassermelone", 3}, {L"\U0001F347", L"grapes trauben", 3},
    {L"\U0001F353", L"strawberry erdbeere", 3}, {L"\U0001F352", L"cherries kirschen", 3}, {L"\U0001F351", L"peach pfirsich", 3}, {L"\U0001F34D", L"pineapple ananas", 3},
    {L"\U0001F965", L"coconut kokosnuss", 3}, {L"\U0001F951", L"avocado", 3}, {L"\U0001F345", L"tomato tomate", 3}, {L"\U0001F955", L"carrot karotte", 3},
    {L"\U0001F33D", L"corn mais", 3}, {L"\U0001F336\uFE0F", L"pepper chili", 3}, {L"\U0001F966", L"broccoli brokkoli", 3}, {L"\U0001F954", L"potato kartoffel", 3},
    {L"\U0001F950", L"croissant gipfeli", 3}, {L"\U0001F35E", L"bread brot", 3}, {L"\U0001F968", L"pretzel brezel", 3}, {L"\U0001F9C0", L"cheese kaese käse", 3},
    {L"\U0001F95A", L"egg ei", 3}, {L"\U0001F373", L"cooking pfanne", 3}, {L"\U0001F953", L"bacon speck", 3}, {L"\U0001F354", L"burger hamburger", 3},
    {L"\U0001F35F", L"fries pommes", 3}, {L"\U0001F355", L"pizza", 3}, {L"\U0001F32D", L"hot dog", 3}, {L"\U0001F96A", L"sandwich", 3},
    {L"\U0001F32E", L"taco", 3}, {L"\U0001F32F", L"burrito", 3}, {L"\U0001F957", L"salad salat", 3}, {L"\U0001F35D", L"spaghetti pasta nudeln", 3},
    {L"\U0001F35C", L"ramen nudeln", 3}, {L"\U0001F363", L"sushi", 3}, {L"\U0001F35B", L"curry", 3}, {L"\U0001F366", L"ice cream glace eis", 3},
    {L"\U0001F369", L"donut", 3}, {L"\U0001F36A", L"cookie keks", 3}, {L"\U0001F382", L"birthday cake geburtstag torte", 3}, {L"\U0001F370", L"cake kuchen", 3},
    {L"\U0001F36B", L"chocolate schokolade", 3}, {L"\U0001F36C", L"candy bonbon", 3}, {L"\U0001F37F", L"popcorn", 3}, {L"\u2615", L"coffee kaffee", 3},
    {L"\U0001F375", L"tea tee", 3}, {L"\U0001F964", L"drink cup", 3}, {L"\U0001F37A", L"beer bier", 3}, {L"\U0001F37B", L"cheers prost bier", 3},
    {L"\U0001F377", L"wine wein", 3}, {L"\U0001F942", L"champagne anstossen prost", 3}, {L"\U0001F379", L"cocktail", 3}, {L"\U0001F9C3", L"juice box", 3},
    {L"\u26BD", L"soccer fussball fußball", 4}, {L"\U0001F3C0", L"basketball", 4}, {L"\U0001F3C8", L"football", 4}, {L"\u26BE", L"baseball", 4},
    {L"\U0001F3BE", L"tennis", 4}, {L"\U0001F3D0", L"volleyball", 4}, {L"\U0001F3D3", L"ping pong tischtennis", 4}, {L"\U0001F3F8", L"badminton", 4},
    {L"\U0001F94A", L"boxing boxen", 4}, {L"\u26F3", L"golf", 4}, {L"\u26F8\uFE0F", L"ice skate", 4}, {L"\U0001F3BF", L"ski", 4},
    {L"\U0001F3C2", L"snowboard", 4}, {L"\U0001F3CB\uFE0F", L"weight lifting gym", 4}, {L"\U0001F6B4", L"biking velo fahrrad", 4}, {L"\U0001F3CA", L"swimming schwimmen", 4},
    {L"\U0001F3C6", L"trophy pokal", 4}, {L"\U0001F947", L"gold medal medaille", 4}, {L"\U0001F948", L"silver medal", 4}, {L"\U0001F949", L"bronze medal", 4},
    {L"\U0001F3AE", L"video game gaming controller", 4}, {L"\U0001F579\uFE0F", L"joystick", 4}, {L"\U0001F3B2", L"dice wuerfel würfel", 4}, {L"\u265F\uFE0F", L"chess schach", 4},
    {L"\U0001F3AF", L"target ziel", 4}, {L"\U0001F3B3", L"bowling", 4}, {L"\U0001F3A8", L"art kunst malen", 4}, {L"\U0001F3AC", L"clapper film", 4},
    {L"\U0001F3A4", L"microphone mikrofon singen", 4}, {L"\U0001F3A7", L"headphones kopfhoerer kopfhörer", 4}, {L"\U0001F3B8", L"guitar gitarre", 4}, {L"\U0001F3B9", L"piano klavier", 4},
    {L"\U0001F941", L"drum trommel", 4}, {L"\U0001F3BB", L"violin geige", 4}, {L"\U0001F389", L"party popper tada feiern", 4}, {L"\U0001F38A", L"confetti konfetti", 4},
    {L"\U0001F388", L"balloon ballon", 4}, {L"\U0001F381", L"gift geschenk", 4}, {L"\U0001F384", L"christmas tree weihnachtsbaum", 4}, {L"\U0001F383", L"pumpkin kuerbis kürbis halloween", 4},
    {L"\U0001F697", L"car auto", 5}, {L"\U0001F695", L"taxi", 5}, {L"\U0001F68C", L"bus", 5}, {L"\U0001F3CE\uFE0F", L"racing car rennauto", 5},
    {L"\U0001F693", L"police car polizei", 5}, {L"\U0001F691", L"ambulance krankenwagen", 5}, {L"\U0001F692", L"fire engine feuerwehr", 5}, {L"\U0001F69A", L"truck lastwagen", 5},
    {L"\U0001F6B2", L"bicycle velo fahrrad", 5}, {L"\U0001F6F4", L"scooter", 5}, {L"\U0001F3CD\uFE0F", L"motorcycle motorrad", 5}, {L"\U0001F682", L"train zug", 5},
    {L"\U0001F684", L"high speed train", 5}, {L"\U0001F68A", L"tram", 5}, {L"\u2708\uFE0F", L"airplane flugzeug", 5}, {L"\U0001F681", L"helicopter helikopter", 5},
    {L"\U0001F680", L"rocket rakete", 5}, {L"\U0001F6F8", L"ufo", 5}, {L"\u26F5", L"sailboat segelboot", 5}, {L"\U0001F6A2", L"ship schiff", 5},
    {L"\u2693", L"anchor anker", 5}, {L"\u26FD", L"fuel tankstelle", 5}, {L"\U0001F6A6", L"traffic light ampel", 5}, {L"\U0001F5FA\uFE0F", L"map karte", 5},
    {L"\U0001F3D4\uFE0F", L"mountain berg", 5}, {L"\U0001F3D6\uFE0F", L"beach strand", 5}, {L"\U0001F3DD\uFE0F", L"island insel", 5}, {L"\U0001F3E0", L"house haus", 5},
    {L"\U0001F3E2", L"office buero büro", 5}, {L"\U0001F3E5", L"hospital spital", 5}, {L"\U0001F3EB", L"school schule", 5}, {L"\U0001F3F0", L"castle schloss", 5},
    {L"\U0001F5FC", L"tower turm", 5}, {L"\U0001F5FD", L"statue liberty", 5}, {L"\u26EA", L"church kirche", 5}, {L"\U0001F3A1", L"ferris wheel riesenrad", 5},
    {L"\U0001F303", L"night city nacht", 5}, {L"\U0001F305", L"sunrise sonnenaufgang", 5}, {L"\U0001F307", L"sunset sonnenuntergang", 5}, {L"\U0001F309", L"bridge bruecke brücke", 5},
    {L"\u231A", L"watch uhr", 6}, {L"\U0001F4F1", L"phone handy", 6}, {L"\U0001F4BB", L"laptop computer", 6}, {L"\U0001F5A5\uFE0F", L"desktop computer pc", 6},
    {L"\u2328\uFE0F", L"keyboard tastatur", 6}, {L"\U0001F5B1\uFE0F", L"mouse maus", 6}, {L"\U0001F4BE", L"floppy diskette speichern", 6}, {L"\U0001F4BF", L"cd", 6},
    {L"\U0001F4F7", L"camera kamera", 6}, {L"\U0001F4F9", L"video camera", 6}, {L"\U0001F4FA", L"tv fernseher", 6}, {L"\U0001F4FB", L"radio", 6},
    {L"\u23F0", L"alarm wecker", 6}, {L"\u23F3", L"hourglass sanduhr", 6}, {L"\U0001F50B", L"battery batterie", 6}, {L"\U0001F50C", L"plug stecker", 6},
    {L"\U0001F4A1", L"bulb idee gluehbirne glühbirne", 6}, {L"\U0001F526", L"flashlight taschenlampe", 6}, {L"\U0001F56F\uFE0F", L"candle kerze", 6}, {L"\U0001F4B8", L"money flying geld", 6},
    {L"\U0001F4B5", L"dollar", 6}, {L"\U0001F4B6", L"euro", 6}, {L"\U0001F4B3", L"credit card karte", 6}, {L"\U0001F48E", L"gem diamant", 6},
    {L"\U0001F527", L"wrench schraubenschluessel", 6}, {L"\U0001F528", L"hammer", 6}, {L"\U0001F6E0\uFE0F", L"tools werkzeug", 6}, {L"\u2699\uFE0F", L"gear zahnrad einstellungen", 6},
    {L"\U0001F52B", L"water pistol", 6}, {L"\U0001F52E", L"crystal ball", 6}, {L"\U0001F48A", L"pill tablette", 6}, {L"\U0001F489", L"syringe spritze", 6},
    {L"\U0001F9EC", L"dna", 6}, {L"\U0001F52C", L"microscope mikroskop", 6}, {L"\U0001F52D", L"telescope teleskop", 6}, {L"\U0001F6AA", L"door tuer tür", 6},
    {L"\U0001F6CF\uFE0F", L"bed bett", 6}, {L"\U0001F6BF", L"shower dusche", 6}, {L"\U0001F6D2", L"cart einkaufswagen", 6}, {L"\U0001F381", L"present geschenk", 6},
    {L"\u2709\uFE0F", L"envelope brief mail", 6}, {L"\U0001F4E6", L"package paket", 6}, {L"\U0001F4DD", L"memo notiz", 6}, {L"\U0001F4C5", L"calendar kalender", 6},
    {L"\U0001F4CC", L"pin", 6}, {L"\U0001F4CE", L"paperclip bueroklammer", 6}, {L"\u2702\uFE0F", L"scissors schere", 6}, {L"\U0001F4DA", L"books buecher bücher", 6},
    {L"\U0001F4D6", L"book buch", 6}, {L"\U0001F4F0", L"newspaper zeitung", 6}, {L"\U0001F50D", L"magnifier lupe suchen", 6}, {L"\U0001F512", L"lock schloss", 6},
    {L"\U0001F511", L"key schluessel schlüssel", 6}, {L"\U0001F4CA", L"chart diagramm", 6}, {L"\U0001F4C8", L"chart up steigend", 6}, {L"\U0001F4C9", L"chart down fallend", 6},
    {L"\u2705", L"check haken ok erledigt", 7}, {L"\u2714\uFE0F", L"check mark haken", 7}, {L"\u274C", L"cross x nein falsch", 7}, {L"\u2753", L"question frage", 7},
    {L"\u2757", L"exclamation ausrufezeichen", 7}, {L"\u26A0\uFE0F", L"warning warnung", 7}, {L"\U0001F6AB", L"prohibited verboten", 7}, {L"\u26D4", L"no entry", 7},
    {L"\u267B\uFE0F", L"recycle", 7}, {L"\U0001F504", L"repeat wiederholen", 7}, {L"\u2795", L"plus", 7}, {L"\u2796", L"minus", 7},
    {L"\u2797", L"divide geteilt", 7}, {L"\u2716\uFE0F", L"multiply mal", 7}, {L"\u27A1\uFE0F", L"right arrow pfeil rechts", 7}, {L"\u2B05\uFE0F", L"left arrow pfeil links", 7},
    {L"\u2B06\uFE0F", L"up arrow pfeil oben", 7}, {L"\u2B07\uFE0F", L"down arrow pfeil unten", 7}, {L"\U0001F51D", L"top", 7}, {L"\U0001F195", L"new neu", 7},
    {L"\U0001F197", L"ok", 7}, {L"\U0001F192", L"cool", 7}, {L"\U0001F193", L"free gratis", 7}, {L"\u2139\uFE0F", L"info", 7},
    {L"\U0001F534", L"red circle rot kreis", 7}, {L"\U0001F7E0", L"orange circle", 7}, {L"\U0001F7E1", L"yellow circle gelb", 7}, {L"\U0001F7E2", L"green circle gruen grün", 7},
    {L"\U0001F535", L"blue circle blau", 7}, {L"\U0001F7E3", L"purple circle lila", 7}, {L"\u26AB", L"black circle schwarz", 7}, {L"\u26AA", L"white circle weiss", 7},
    {L"\U0001F7E5", L"red square", 7}, {L"\U0001F7E9", L"green square", 7}, {L"\U0001F7E6", L"blue square", 7}, {L"\U0001F536", L"orange diamond", 7},
    {L"\U0001F3B5", L"music note musik", 7}, {L"\U0001F3B6", L"notes musik", 7}, {L"\U0001F514", L"bell glocke", 7}, {L"\U0001F515", L"no bell stumm", 7},
    {L"\U0001F507", L"mute stumm", 7}, {L"\U0001F50A", L"loud laut", 7}, {L"\U0001F4E2", L"loudspeaker", 7}, {L"\U0001F4E3", L"megaphone", 7},
    {L"\u00A9\uFE0F", L"copyright", 7}, {L"\u00AE\uFE0F", L"registered", 7}, {L"\u2122\uFE0F", L"trademark", 7}, {L"\U0001F4F4", L"phone off", 7},
    {L"\u262E\uFE0F", L"peace frieden", 7}, {L"\u262F\uFE0F", L"yin yang", 7}, {L"\u2648", L"aries widder", 7}, {L"\u264C", L"leo loewe löwe", 7},
    {L"\U0001F1E8\U0001F1ED", L"switzerland schweiz flag flagge ch", 8}, {L"\U0001F1E9\U0001F1EA", L"germany deutschland flag", 8}, {L"\U0001F1E6\U0001F1F9", L"austria oesterreich österreich", 8},
    {L"\U0001F1EB\U0001F1F7", L"france frankreich", 8}, {L"\U0001F1EE\U0001F1F9", L"italy italien", 8}, {L"\U0001F1EA\U0001F1F8", L"spain spanien", 8},
    {L"\U0001F1EC\U0001F1E7", L"united kingdom england", 8}, {L"\U0001F1FA\U0001F1F8", L"usa united states amerika", 8}, {L"\U0001F1E8\U0001F1E6", L"canada kanada", 8},
    {L"\U0001F1EF\U0001F1F5", L"japan", 8}, {L"\U0001F1E8\U0001F1F3", L"china", 8}, {L"\U0001F1EE\U0001F1F3", L"india indien", 8},
    {L"\U0001F1F7\U0001F1FA", L"russia russland", 8}, {L"\U0001F1F9\U0001F1F7", L"turkey tuerkei türkei", 8}, {L"\U0001F1E7\U0001F1F7", L"brazil brasilien", 8},
    {L"\U0001F1F3\U0001F1F1", L"netherlands niederlande", 8}, {L"\U0001F1F5\U0001F1F9", L"portugal", 8}, {L"\U0001F1F8\U0001F1EA", L"sweden schweden", 8},
    {L"\U0001F1F3\U0001F1F4", L"norway norwegen", 8}, {L"\U0001F1EC\U0001F1F7", L"greece griechenland", 8}, {L"\U0001F1FA\U0001F1E6", L"ukraine", 8},
    {L"\U0001F1F5\U0001F1F1", L"poland polen", 8}, {L"\U0001F1E6\U0001F1F7", L"argentina argentinien", 8}, {L"\U0001F1E6\U0001F1FA", L"australia australien", 8},
    {L"\U0001F3F3\uFE0F\u200D\U0001F308", L"rainbow flag pride", 8}, {L"\U0001F3C1", L"checkered flag ziel", 8}, {L"\U0001F6A9", L"red flag", 8}, {L"\U0001F3F4", L"black flag", 8},
};
static const int kCount = (int)(sizeof(kList) / sizeof(kList[0]));

static IDWriteTextFormat* EmojiFont(float px) {
    static std::map<int, ComPtr<IDWriteTextFormat>> cache;
    auto it = cache.find((int)px);
    if (it != cache.end()) return it->second.Get();
    ComPtr<IDWriteTextFormat> f;
    gfx.dw->CreateTextFormat(L"Segoe UI Emoji", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, px, L"en-us", &f);
    if (f) { f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER); f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP); }
    cache[(int)px] = f;
    return f.Get();
}

static void DrawEmoji(ID2D1DeviceContext* dc, const std::wstring& e, const D2D1_RECT_F& r, float px) {
    IDWriteTextFormat* f = EmojiFont(px);
    if (!f) return;
    dc->DrawTextW(e.c_str(), (UINT32)e.size(), f, r, Brush(dc, Hex(0x000000)), D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
}

// Types the emoji into the window that has the keyboard focus.
static void TypeText(const std::wstring& s) {
    std::vector<INPUT> in;
    for (wchar_t c : s) {
        INPUT d{}; d.type = INPUT_KEYBOARD; d.ki.wScan = c; d.ki.dwFlags = KEYEVENTF_UNICODE;
        INPUT u = d; u.ki.dwFlags |= KEYEVENTF_KEYUP;
        in.push_back(d); in.push_back(u);
    }
    SendInput((UINT)in.size(), in.data(), sizeof(INPUT));
}

class Picker : public Layer {
public:
    HWND target = nullptr;
    TextEdit search;
    int cat = -1;          // -1 recent and all
    float scroll = 0;
    int hover = -1;
    float mx = -1, my = -1;
    std::vector<int> shown;
    std::vector<std::wstring> recent;
    std::vector<std::pair<D2D1_RECT_F, int>> cells;
    std::vector<std::pair<D2D1_RECT_F, int>> catHits;
    D2D1_RECT_F panel{};
    double openedAt = 0;

    float M() const { return S(24); }
    void init() {
        create(L"QuasarOS Emoji", true, true);
        int W = (int)(S(372) + 2 * M()), H = (int)(S(430) + 2 * M());
        setBounds(0, 0, W, H);
        panel = D2D1::RectF(M(), M(), (float)W - M(), (float)H - M());
        setHitRegion({{panel, S(14)}});
        shell.add(this);
        search.multiline = false;
    }
    void loadRecent() {
        recent.clear();
        std::wstring s = SettingS(L"emojiRecent");
        for (auto& e : store::Split(s, L' ')) if (!e.empty()) recent.push_back(e);
    }
    void addRecent(const std::wstring& e) {
        recent.erase(std::remove(recent.begin(), recent.end(), e), recent.end());
        recent.insert(recent.begin(), e);
        if (recent.size() > 24) recent.resize(24);
        std::wstring s;
        for (auto& r : recent) { if (!s.empty()) s += L" "; s += r; }
        SetSettingS(L"emojiRecent", s);
    }
    void filter() {
        shown.clear();
        std::wstring q = ToLower(search.text);
        for (int i = 0; i < kCount; ++i) {
            if (!q.empty()) {
                std::wstring w = kList[i].words;
                bool hit = false;
                for (auto& word : store::Split(w, L' ')) if (word.rfind(q, 0) == 0) { hit = true; break; }
                if (!hit && q.size() >= 3 && w.find(q) != std::wstring::npos) hit = true;
                if (!hit) continue;
            } else if (cat >= 0 && kList[i].cat != cat) continue;
            shown.push_back(i);
        }
        scroll = 0;
        hover = -1;
        invalidate();
    }
    void open() {
        target = GetForegroundWindow();
        loadRecent();
        search.set(L"");
        search.focus = true;
        cat = -1;
        filter();
        // near the text caret of the app in front, else near the mouse
        POINT pt{};
        GUITHREADINFO gi{sizeof(gi)};
        if (target && GetGUIThreadInfo(GetWindowThreadProcessId(target, nullptr), &gi) && gi.hwndCaret) {
            pt.x = gi.rcCaret.left; pt.y = gi.rcCaret.bottom;
            ClientToScreen(gi.hwndCaret, &pt);
        } else GetCursorPos(&pt);
        RECT m = g.monitor;
        int nx = std::clamp((int)pt.x - (int)M(), (int)m.left, (int)m.right - w);
        int ny = pt.y + Si(6);
        if (ny + h > m.bottom) ny = std::max((int)m.top, (int)pt.y - h - Si(20));
        setBounds(nx, ny, w, h);
        openedAt = NowSeconds();
        show(true, true);
        if (!g.headless) { apps::ForceForeground(hwnd); SetFocus(hwnd); SetTimer(hwnd, 1, 500, nullptr); }
    }
    void close() {
        if (!visible()) return;
        if (!g.headless) KillTimer(hwnd, 1);
        show(false);
    }
    void choose(const std::wstring& e) {
        addRecent(e);
        close();
        HWND t = target;
        if (g.headless) { Log(L"emoji: chose %s", e.c_str()); return; }
        if (t && IsWindow(t)) apps::ForceForeground(t);
        std::wstring copy = e;
        SetTimer(g.mainWnd, 0x4E30, 80, nullptr);
        pending = copy;
    }
    static std::wstring pending;

    bool usesGlass() const override { return false; }
    bool darkContent() const override { return g.dark; }
    void draw(ID2D1DeviceContext* dc) override {
        dc->Clear(D2D1::ColorF(0, 0, 0, 0));
        AppPal p = Pal();
        D2D1_RECT_F r = panel;
        for (int i = 10; i >= 1; --i) {
            float t = i / 10.0f, gr = S(18) * t;
            dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left - gr, r.top - gr + S(8) * t, r.right + gr, r.bottom + gr + S(8) * t), S(14) + gr, S(14) + gr),
                                     Brush(dc, Rgba(0, 0, 0, (g.dark ? 0.06f : 0.03f) * (1 - t * 0.7f))));
        }
        dc->FillRoundedRectangle(D2D1::RoundedRect(r, S(14), S(14)), Brush(dc, g.dark ? Hex(0x2A2A2C) : Hex(0xF7F7F9)));
        dc->DrawRoundedRectangle(D2D1::RoundedRect(r, S(14), S(14)), Brush(dc, p.border), 1.0f);
        D2D1_RECT_F sr = D2D1::RectF(r.left + S(12), r.top + S(12), r.right - S(12), r.top + S(40));
        DrawSearchField(dc, sr, search, T(L"Emoji suchen", L"Search Emoji"));
        // categories (bottom)
        const wchar_t* catIcons[] = {L"\U0001F552", L"\U0001F600", L"\U0001F44B", L"\U0001F43B", L"\U0001F354", L"\u26BD", L"\U0001F697", L"\U0001F4A1", L"\u2764\uFE0F", L"\U0001F3F3\uFE0F"};
        float cy0 = r.bottom - S(40), cw = (r.right - r.left - S(16)) / 10;
        dc->DrawLine(D2D1::Point2F(r.left, cy0), D2D1::Point2F(r.right, cy0), Brush(dc, p.sep), 1.0f);
        catHits.clear();
        for (int i = 0; i < 10; ++i) {
            D2D1_RECT_F cr = RectF(r.left + S(8) + i * cw, cy0 + S(5), cw, S(30));
            bool on = search.text.empty() && cat == i - 1;
            if (on) dc->FillRoundedRectangle(D2D1::RoundedRect(cr, S(7), S(7)), Brush(dc, p.sel));
            DrawEmoji(dc, catIcons[i], cr, S(16));
            catHits.push_back({cr, i - 1});
        }
        // grid
        D2D1_RECT_F grid = D2D1::RectF(r.left + S(8), sr.bottom + S(8), r.right - S(8), cy0 - S(4));
        dc->PushAxisAlignedClip(grid, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        cells.clear();
        float cell = (grid.right - grid.left) / 8;
        float y = grid.top - scroll;
        auto section = [&](const std::wstring& t) {
            DrawText(dc, t, Font(S(11), Weight::Semibold), D2D1::RectF(grid.left + S(6), y, grid.right, y + S(18)), p.sub, true);
            y += S(20);
        };
        auto gridOf = [&](const std::vector<std::wstring>& list, int base) {
            for (int k = 0; k < (int)list.size(); ++k) {
                D2D1_RECT_F c = RectF(grid.left + (k % 8) * cell, y + (k / 8) * cell, cell, cell);
                if (c.bottom >= grid.top && c.top <= grid.bottom) {
                    if (PtIn(c, mx, my)) dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(c.left + S(2), c.top + S(2), c.right - S(2), c.bottom - S(2)), S(8), S(8)), Brush(dc, p.sel));
                    DrawEmoji(dc, list[k], c, S(24));
                }
                cells.push_back({c, base + k});
            }
            y += ((int)list.size() + 7) / 8 * cell;
        };
        if (search.text.empty() && cat < 0 && !recent.empty()) {
            section(T(L"Häufig benutzt", L"Frequently Used"));
            gridOf(recent, 100000);
            y += S(6);
        }
        if (search.text.empty() && cat < 0) section(T(L"Alle Emojis", L"All Emoji"));
        std::vector<std::wstring> list;
        for (int i : shown) list.push_back(kList[i].ch);
        gridOf(list, 0);
        if (shown.empty()) DrawText(dc, T(L"Keine Emojis gefunden", L"No Emoji Found"), Font(S(12.5f), Weight::Regular, true), D2D1::RectF(grid.left, grid.top + S(40), grid.right, grid.top + S(70)), p.sub);
        float total = y + scroll - grid.top;
        scroll = std::clamp(scroll, 0.0f, std::max(0.0f, total - (grid.bottom - grid.top)));
        dc->PopAxisAlignedClip();
    }
    std::wstring at(int id) const { return id >= 100000 ? recent[id - 100000] : kList[shown[id]].ch; }
    void onMouseMove(float x2, float y2) override { mx = x2; my = y2; invalidate(); }
    void onMouseLeave() override { mx = my = -1; invalidate(); }
    void onMouseUp(float x2, float y2, int button) override {
        if (button != 0) return;
        for (auto& c : catHits) if (PtIn(c.first, x2, y2)) { cat = c.second; search.text.clear(); filter(); return; }
        for (auto& c : cells) if (PtIn(c.first, x2, y2) && y2 > panel.top + S(48) && y2 < panel.bottom - S(40)) { choose(at(c.second)); return; }
    }
    void onWheel(float d) override { scroll -= d * S(60); invalidate(); }
    bool onKey(UINT vk, bool down) override {
        if (!down) return true;
        if (vk == VK_ESCAPE) { close(); if (target && IsWindow(target) && !g.headless) apps::ForceForeground(target); return true; }
        if (vk == VK_RETURN) { if (!shown.empty()) choose(kList[shown[0]].ch); return true; }
        if (search.key(vk)) { filter(); return true; }
        return true;
    }
    void onChar(wchar_t c) override { if (search.chr(c)) filter(); }
    void onActivate(bool active) override { if (!active && visible() && NowSeconds() - openedAt > 0.3) close(); }
    LRESULT onOtherMessage(UINT msg, WPARAM wp, LPARAM, bool& handled) override {
        if (msg == WM_TIMER && wp == 1) { handled = true; invalidate(); }
        return 0;
    }
};
std::wstring Picker::pending;

static Picker* g_picker = nullptr;

void Toggle() {
    if (!g_picker) { g_picker = new Picker(); g_picker->init(); }
    if (g_picker->visible()) g_picker->close();
    else g_picker->open();
}
bool IsOpen() { return g_picker && g_picker->visible(); }

// shell timer 0x4E30: the app in front again, then the emoji is typed
void SendPending() {
    if (Picker::pending.empty()) return;
    std::wstring e = Picker::pending;
    Picker::pending.clear();
    TypeText(e);
}

void TestCmd(const std::wstring& cmd) {
    if (!g_picker) { g_picker = new Picker(); g_picker->init(); }
    std::wistringstream ws(cmd);
    std::wstring op;
    ws >> op;
    std::wstring rest;
    std::getline(ws, rest);
    if (!rest.empty() && rest[0] == L' ') rest.erase(0, 1);
    if (op == L"open") { g_picker->open(); g_picker->setBounds(g.monitor.left + Si(700), g.monitor.top + Si(200), g_picker->w, g_picker->h); }
    else if (op == L"search") { g_picker->search.set(rest); g_picker->filter(); }
    else if (op == L"cat") { g_picker->cat = _wtoi(rest.c_str()); g_picker->search.text.clear(); g_picker->filter(); }
    g_picker->invalidate();
}

} // namespace q::emoji
