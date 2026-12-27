// Sorted by English UI text. Each row follows the language order below.
constexpr std::array languages{"en"sv, "es"sv, "fr"sv, "ru"sv, "de"sv, "pt"sv, "it"sv, "nl"sv, "nb"sv, "sv"sv, "fi"sv, "ja"sv, "ko"sv, "pl"sv, "uk"sv, "tr"sv, "ar"sv, "el"sv, "zh"sv, "fa"sv, "sr"sv, "cs"sv, "ro"sv, "hu"sv};
constexpr std::array<std::string_view, languages.size()> messages[]{
    {
        "2D shaded relief"sv, // en
        "Relieve sombreado 2D"sv, // es
        "Relief ombré 2D"sv, // fr
        "Теневой рельеф 2D"sv, // ru
        "2D-Schummerung"sv, // de
        "Relevo sombreado 2D"sv, // pt
        "Rilievo ombreggiato 2D"sv, // it
        "2D-schaduwreliëf"sv, // nl
        "2D-skyggerelieff"sv, // nb
        "2D-skuggrelief"sv, // sv
        "Varjostettu 2D-maasto"sv, // fi
        "2D陰影地形"sv, // ja
        "2D 음영 지형"sv, // ko
        "Cieniowanie 2D"sv, // pl
        "Тіньовий рельєф 2D"sv, // uk
        "2B gölgeli arazi"sv, // tr
        "تضاريس مظللة ثنائية الأبعاد"sv, // ar
        "Σκιασμένο ανάγλυφο 2D"sv, // el
        "二维晕渲地形"sv, // zh
        "سایه‌روشن دوبعدی"sv, // fa
        "Сенчени рељеф 2D"sv, // sr
        "Stínovaný reliéf 2D"sv, // cs
        "Relief umbrit 2D"sv, // ro
        "2D árnyékolt domborzat"sv, // hu
    },
    {
        "3D relief"sv, // en
        "Relieve 3D"sv, // es
        "Relief 3D"sv, // fr
        "Рельеф 3D"sv, // ru
        "3D-Relief"sv, // de
        "Relevo 3D"sv, // pt
        "Rilievo 3D"sv, // it
        "3D-reliëf"sv, // nl
        "3D-relieff"sv, // nb
        "3D-relief"sv, // sv
        "3D-maasto"sv, // fi
        "3D地形"sv, // ja
        "3D 지형"sv, // ko
        "Rzeźba 3D"sv, // pl
        "Рельєф 3D"sv, // uk
        "3B arazi"sv, // tr
        "تضاريس ثلاثية الأبعاد"sv, // ar
        "Ανάγλυφο 3D"sv, // el
        "三维地形"sv, // zh
        "ناهمواری سه‌بعدی"sv, // fa
        "Рељеф 3D"sv, // sr
        "Reliéf 3D"sv, // cs
        "Relief 3D"sv, // ro
        "3D domborzat"sv, // hu
    },
    {
        "3D terrain exploration"sv, // en
        "Exploración 3D"sv, // es
        "Exploration 3D"sv, // fr
        "Обзор рельефа 3D"sv, // ru
        "3D-Geländeansicht"sv, // de
        "Exploração 3D"sv, // pt
        "Esplorazione 3D"sv, // it
        "3D-terreinverkenning"sv, // nl
        "3D-terrengvisning"sv, // nb
        "3D-terrängvy"sv, // sv
        "3D-maastonäkymä"sv, // fi
        "3D地形探索"sv, // ja
        "3D 지형 탐색"sv, // ko
        "Eksploracja 3D"sv, // pl
        "Огляд рельєфу 3D"sv, // uk
        "3B arazi keşfi"sv, // tr
        "استكشاف مجسم"sv, // ar
        "Εξερεύνηση 3D"sv, // el
        "三维地形探索"sv, // zh
        "کاوش سه‌بعدی"sv, // fa
        "Истраживање 3D"sv, // sr
        "Průzkum terénu 3D"sv, // cs
        "Explorare 3D"sv, // ro
        "3D terepszemle"sv, // hu
    },
    {
        "3D with chart fills"sv, // en
        "3D con rellenos"sv, // es
        "3D avec aplats"sv, // fr
        "3D с заливкой карт"sv, // ru
        "3D mit Flächen"sv, // de
        "3D com preenchimento"sv, // pt
        "3D con riempimenti"sv, // it
        "3D met kaartvlakken"sv, // nl
        "3D med kartflater"sv, // nb
        "3D med kartytor"sv, // sv
        "3D karttatäytöillä"sv, // fi
        "海図塗りつぶし付き3D"sv, // ja
        "해도 채움 3D"sv, // ko
        "3D z wypełnieniem"sv, // pl
        "3D із заливкою"sv, // uk
        "Dolgulu 3B"sv, // tr
        "عرض مجسم مع تعبئة"sv, // ar
        "3D με γεμίσματα"sv, // el
        "三维海图填充"sv, // zh
        "سه‌بعدی با رنگ نقشه"sv, // fa
        "3D са испуном"sv, // sr
        "3D s výplněmi"sv, // cs
        "3D cu umplere"sv, // ro
        "3D kitöltéssel"sv, // hu
    },
    {
        "6 minute course"sv, // en
        "Curso a 6 min"sv, // es
        "Route à 6 min"sv, // fr
        "Курс на 6 мин"sv, // ru
        "6-Minuten-Kurs"sv, // de
        "Curso em 6 min"sv, // pt
        "Rotta a 6 min"sv, // it
        "Koers over 6 min"sv, // nl
        "Kurs 6 min"sv, // nb
        "Kurs 6 min"sv, // sv
        "Suunta 6 min"sv, // fi
        "6分間の進路"sv, // ja
        "6분 항로"sv, // ko
        "Kurs na 6 min"sv, // pl
        "Курс на 6 хв"sv, // uk
        "6 dakikalık rota"sv, // tr
        "مسار ٦ دقائق"sv, // ar
        "Πορεία 6 λεπτών"sv, // el
        "6 分钟航向"sv, // zh
        "مسیر ۶ دقیقه‌ای"sv, // fa
        "Курс за 6 мин"sv, // sr
        "Kurz na 6 min"sv, // cs
        "Curs la 6 min"sv, // ro
        "6 perces irány"sv, // hu
    },
    {
        "Above waterline"sv, // en
        "Sobre la línea de flotación"sv, // es
        "Au-dessus de la flottaison"sv, // fr
        "Выше ватерлинии"sv, // ru
        "Über der Wasserlinie"sv, // de
        "Acima da linha de água"sv, // pt
        "Sopra la linea di galleggiamento"sv, // it
        "Boven de waterlijn"sv, // nl
        "Over vannlinjen"sv, // nb
        "Över vattenlinjen"sv, // sv
        "Vesilinjan yläpuolella"sv, // fi
        "水線より上"sv, // ja
        "수면 위"sv, // ko
        "Powyżej linii wodnej"sv, // pl
        "Вище ватерлінії"sv, // uk
        "Su hattının üstünde"sv, // tr
        "فوق خط الماء"sv, // ar
        "Πάνω από την ίσαλο"sv, // el
        "水线以上"sv, // zh
        "بالای خط آب"sv, // fa
        "Изнад водене линије"sv, // sr
        "Nad čarou ponoru"sv, // cs
        "Deasupra liniei de plutire"sv, // ro
        "Vízvonal felett"sv, // hu
    },
    {
        "Accuracy"sv, // en
        "Precisión"sv, // es
        "Précision"sv, // fr
        "Точность"sv, // ru
        "Genauigkeit"sv, // de
        "Precisão"sv, // pt
        "Precisione"sv, // it
        "Precisie"sv, // nl
        "Nøyaktighet"sv, // nb
        "Noggrannhet"sv, // sv
        "Tarkkuus"sv, // fi
        "精度"sv, // ja
        "정확도"sv, // ko
        "Dokładność"sv, // pl
        "Точність"sv, // uk
        "Doğruluk"sv, // tr
        "الدقة"sv, // ar
        "Ακρίβεια"sv, // el
        "精度"sv, // zh
        "دقت"sv, // fa
        "Тачност"sv, // sr
        "Přesnost"sv, // cs
        "Precizie"sv, // ro
        "Pontosság"sv, // hu
    },
    {
        "Accuracy circle"sv, // en
        "Círculo de precisión"sv, // es
        "Cercle de précision"sv, // fr
        "Круг точности"sv, // ru
        "Genauigkeitskreis"sv, // de
        "Círculo de precisão"sv, // pt
        "Cerchio di precisione"sv, // it
        "Nauwkeurigheidscirkel"sv, // nl
        "Nøyaktighetssirkel"sv, // nb
        "Noggrannhetscirkel"sv, // sv
        "Tarkkuusympyrä"sv, // fi
        "精度円"sv, // ja
        "정확도 원"sv, // ko
        "Okrąg dokładności"sv, // pl
        "Коло точності"sv, // uk
        "Doğruluk çemberi"sv, // tr
        "دائرة الدقة"sv, // ar
        "Κύκλος ακρίβειας"sv, // el
        "精度圆"sv, // zh
        "دایره دقت"sv, // fa
        "Круг тачности"sv, // sr
        "Kruh přesnosti"sv, // cs
        "Cerc de precizie"sv, // ro
        "Pontossági kör"sv, // hu
    },
    {
        "Active"sv, // en
        "Activa"sv, // es
        "Actif"sv, // fr
        "Активен"sv, // ru
        "Aktiv"sv, // de
        "Ativa"sv, // pt
        "Attivo"sv, // it
        "Actief"sv, // nl
        "Aktivt"sv, // nb
        "Aktivt"sv, // sv
        "Aktiivi"sv, // fi
        "有効"sv, // ja
        "활성"sv, // ko
        "Aktywna"sv, // pl
        "Активний"sv, // uk
        "Etkin"sv, // tr
        "نشطة"sv, // ar
        "Ενεργό"sv, // el
        "当前"sv, // zh
        "فعال"sv, // fa
        "Активан"sv, // sr
        "Aktivní"sv, // cs
        "Activ"sv, // ro
        "Aktív"sv, // hu
    },
    {
        "Add"sv, // en
        "Añadir"sv, // es
        "Ajouter"sv, // fr
        "Добавить"sv, // ru
        "Hinzufügen"sv, // de
        "Adicionar"sv, // pt
        "Aggiungi"sv, // it
        "Toevoegen"sv, // nl
        "Legg til"sv, // nb
        "Lägg till"sv, // sv
        "Lisää"sv, // fi
        "追加"sv, // ja
        "추가"sv, // ko
        "Dodaj"sv, // pl
        "Додати"sv, // uk
        "Ekle"sv, // tr
        "إضافة"sv, // ar
        "Προσθήκη"sv, // el
        "添加"sv, // zh
        "افزودن"sv, // fa
        "Додај"sv, // sr
        "Přidat"sv, // cs
        "Adaugă"sv, // ro
        "Hozzáadás"sv, // hu
    },
    {
        "Age"sv, // en
        "Antigüedad"sv, // es
        "Âge"sv, // fr
        "Давность"sv, // ru
        "Alter"sv, // de
        "Idade"sv, // pt
        "Età"sv, // it
        "Leeftijd"sv, // nl
        "Alder"sv, // nb
        "Ålder"sv, // sv
        "Ikä"sv, // fi
        "経過"sv, // ja
        "경과"sv, // ko
        "Wiek"sv, // pl
        "Давність"sv, // uk
        "Yaş"sv, // tr
        "العمر"sv, // ar
        "Ηλικία"sv, // el
        "时龄"sv, // zh
        "سن"sv, // fa
        "Старост"sv, // sr
        "Stáří"sv, // cs
        "Vechime"sv, // ro
        "Kor"sv, // hu
    },
    {
        "Antenna elevation"sv, // en
        "Elevación de la antena"sv, // es
        "Hauteur de l’antenne"sv, // fr
        "Высота антенны"sv, // ru
        "Antennenhöhe"sv, // de
        "Altura da antena"sv, // pt
        "Altezza dell’antenna"sv, // it
        "Antennehoogte"sv, // nl
        "Antennehøyde"sv, // nb
        "Antennhöjd"sv, // sv
        "Antennin korkeus"sv, // fi
        "アンテナの高さ"sv, // ja
        "안테나 높이"sv, // ko
        "Wysokość anteny"sv, // pl
        "Висота антени"sv, // uk
        "Anten yüksekliği"sv, // tr
        "ارتفاع الهوائي"sv, // ar
        "Ύψος κεραίας"sv, // el
        "天线高度"sv, // zh
        "ارتفاع آنتن"sv, // fa
        "Висина антене"sv, // sr
        "Výška antény"sv, // cs
        "Înălțimea antenei"sv, // ro
        "Antenna magassága"sv, // hu
    },
    {
        "Apply"sv, // en
        "Aplicar"sv, // es
        "Appliquer"sv, // fr
        "Применить"sv, // ru
        "Anwenden"sv, // de
        "Aplicar"sv, // pt
        "Applica"sv, // it
        "Toepassen"sv, // nl
        "Bruk"sv, // nb
        "Tillämpa"sv, // sv
        "Käytä"sv, // fi
        "適用"sv, // ja
        "적용"sv, // ko
        "Zastosuj"sv, // pl
        "Застосувати"sv, // uk
        "Uygula"sv, // tr
        "تطبيق"sv, // ar
        "Εφαρμογή"sv, // el
        "应用"sv, // zh
        "اعمال"sv, // fa
        "Примени"sv, // sr
        "Použít"sv, // cs
        "Aplică"sv, // ro
        "Alkalmaz"sv, // hu
    },
    {
        "Arriving"sv, // en
        "Llegada"sv, // es
        "Arrivée"sv, // fr
        "Конечный"sv, // ru
        "Ankunft"sv, // de
        "Chegada"sv, // pt
        "Arrivo"sv, // it
        "Aankomst"sv, // nl
        "Ankomst"sv, // nb
        "Ankomst"sv, // sv
        "Tulo"sv, // fi
        "到着方位"sv, // ja
        "도착"sv, // ko
        "Końcowy"sv, // pl
        "Кінцевий"sv, // uk
        "Varış"sv, // tr
        "الوصول"sv, // ar
        "Άφιξη"sv, // el
        "到达方位"sv, // zh
        "رسیدن"sv, // fa
        "Долазни"sv, // sr
        "Konečný"sv, // cs
        "Sosire"sv, // ro
        "Érkezés"sv, // hu
    },
    {
        "At waterline"sv, // en
        "En la línea de flotación"sv, // es
        "À la flottaison"sv, // fr
        "На ватерлинии"sv, // ru
        "Auf der Wasserlinie"sv, // de
        "Na linha de água"sv, // pt
        "Alla linea di galleggiamento"sv, // it
        "Op de waterlijn"sv, // nl
        "Ved vannlinjen"sv, // nb
        "Vid vattenlinjen"sv, // sv
        "Vesilinjalla"sv, // fi
        "水線上"sv, // ja
        "수면과 같은 높이"sv, // ko
        "Na linii wodnej"sv, // pl
        "На ватерлінії"sv, // uk
        "Su hattı seviyesinde"sv, // tr
        "عند خط الماء"sv, // ar
        "Στην ίσαλο"sv, // el
        "与水线齐平"sv, // zh
        "روی خط آب"sv, // fa
        "На воденој линији"sv, // sr
        "Na čáře ponoru"sv, // cs
        "La linia de plutire"sv, // ro
        "A vízvonalon"sv, // hu
    },
    {
        "Auto"sv, // en
        "Auto"sv, // es
        "Auto"sv, // fr
        "Авто"sv, // ru
        "Auto"sv, // de
        "Auto"sv, // pt
        "Auto"sv, // it
        "Auto"sv, // nl
        "Auto"sv, // nb
        "Auto"sv, // sv
        "Auto"sv, // fi
        "自動"sv, // ja
        "자동"sv, // ko
        "Auto"sv, // pl
        "Авто"sv, // uk
        "Oto"sv, // tr
        "تلقائي"sv, // ar
        "Αυτόμ."sv, // el
        "自动"sv, // zh
        "خودکار"sv, // fa
        "Ауто"sv, // sr
        "Auto"sv, // cs
        "Auto"sv, // ro
        "Auto"sv, // hu
    },
    {
        "Available"sv, // en
        "Disponible"sv, // es
        "Disponible"sv, // fr
        "Доступно"sv, // ru
        "Verfügbar"sv, // de
        "Disponível"sv, // pt
        "Disponibile"sv, // it
        "Beschikbaar"sv, // nl
        "Tilgjengelig"sv, // nb
        "Tillgänglig"sv, // sv
        "Saatavilla"sv, // fi
        "利用可能"sv, // ja
        "사용 가능"sv, // ko
        "Dostępna"sv, // pl
        "Доступно"sv, // uk
        "Kullanılabilir"sv, // tr
        "متاح"sv, // ar
        "Διαθέσιμο"sv, // el
        "可用"sv, // zh
        "در دسترس"sv, // fa
        "Доступно"sv, // sr
        "Dostupné"sv, // cs
        "Disponibil"sv, // ro
        "Elérhető"sv, // hu
    },
    {
        "Back"sv, // en
        "Atrás"sv, // es
        "Retour"sv, // fr
        "Назад"sv, // ru
        "Zurück"sv, // de
        "Voltar"sv, // pt
        "Indietro"sv, // it
        "Terug"sv, // nl
        "Tilbake"sv, // nb
        "Bakåt"sv, // sv
        "Takaisin"sv, // fi
        "戻る"sv, // ja
        "이전"sv, // ko
        "Wstecz"sv, // pl
        "Назад"sv, // uk
        "Geri"sv, // tr
        "رجوع"sv, // ar
        "Πίσω"sv, // el
        "返回"sv, // zh
        "بازگشت"sv, // fa
        "Назад"sv, // sr
        "Zpět"sv, // cs
        "Înapoi"sv, // ro
        "Vissza"sv, // hu
    },
    {
        "Band"sv, // en
        "Banda"sv, // es
        "Bande"sv, // fr
        "Уровень"sv, // ru
        "Stufe"sv, // de
        "Faixa"sv, // pt
        "Fascia"sv, // it
        "Band"sv, // nl
        "Bånd"sv, // nb
        "Band"sv, // sv
        "Taso"sv, // fi
        "バンド"sv, // ja
        "단계"sv, // ko
        "Pasmo"sv, // pl
        "Рівень"sv, // uk
        "Bant"sv, // tr
        "نطاق"sv, // ar
        "Ζώνη"sv, // el
        "级别"sv, // zh
        "باند"sv, // fa
        "Појас"sv, // sr
        "Pásmo"sv, // cs
        "Bandă"sv, // ro
        "Sáv"sv, // hu
    },
    {
        "Basemap coastline"sv, // en
        "Costa del mapa base"sv, // es
        "Côte du fond de carte"sv, // fr
        "Берег базовой карты"sv, // ru
        "Basiskarte Küste"sv, // de
        "Costa do mapa base"sv, // pt
        "Costa di base"sv, // it
        "Basiskaart kust"sv, // nl
        "Grunnkart kyst"sv, // nb
        "Baskarta kust"sv, // sv
        "Pohjakartan ranta"sv, // fi
        "基本図の海岸線"sv, // ja
        "기본도 해안선"sv, // ko
        "Brzeg podkładu"sv, // pl
        "Берег базової карти"sv, // uk
        "Altlık kıyı"sv, // tr
        "ساحل الخريطة الأساسية"sv, // ar
        "Ακτή υποβάθρου"sv, // el
        "底图海岸线"sv, // zh
        "ساحل نقشه پایه"sv, // fa
        "Обала подлоге"sv, // sr
        "Pobřeží podkladu"sv, // cs
        "Coastă hartă de bază"sv, // ro
        "Alaptérkép partvonala"sv, // hu
    },
    {
        "Basemap land"sv, // en
        "Tierra del mapa base"sv, // es
        "Terre du fond de carte"sv, // fr
        "Суша базовой карты"sv, // ru
        "Basiskarte Land"sv, // de
        "Terra do mapa base"sv, // pt
        "Terra di base"sv, // it
        "Basiskaart land"sv, // nl
        "Grunnkart land"sv, // nb
        "Baskarta land"sv, // sv
        "Pohjakartan maa"sv, // fi
        "基本図の陸地"sv, // ja
        "기본도 육지"sv, // ko
        "Ląd podkładu"sv, // pl
        "Суша базової карти"sv, // uk
        "Altlık kara"sv, // tr
        "يابسة الخريطة الأساسية"sv, // ar
        "Ξηρά υποβάθρου"sv, // el
        "底图陆地"sv, // zh
        "خشکی نقشه پایه"sv, // fa
        "Копно подлоге"sv, // sr
        "Pevnina podkladu"sv, // cs
        "Uscat hartă de bază"sv, // ro
        "Alaptérkép szárazföldje"sv, // hu
    },
    {
        "Basemap water"sv, // en
        "Agua del mapa base"sv, // es
        "Eau du fond de carte"sv, // fr
        "Вода базовой карты"sv, // ru
        "Basiskarte Wasser"sv, // de
        "Água do mapa base"sv, // pt
        "Acqua di base"sv, // it
        "Basiskaart water"sv, // nl
        "Grunnkart vann"sv, // nb
        "Baskarta vatten"sv, // sv
        "Pohjakartan vesi"sv, // fi
        "基本図の水域"sv, // ja
        "기본도 수역"sv, // ko
        "Wody podkładu"sv, // pl
        "Вода базової карти"sv, // uk
        "Altlık su"sv, // tr
        "مياه الخريطة الأساسية"sv, // ar
        "Νερό υποβάθρου"sv, // el
        "底图水域"sv, // zh
        "آب نقشه پایه"sv, // fa
        "Вода подлоге"sv, // sr
        "Voda podkladu"sv, // cs
        "Apă hartă de bază"sv, // ro
        "Alaptérkép vizei"sv, // hu
    },
    {
        "Below waterline"sv, // en
        "Bajo la línea de flotación"sv, // es
        "Sous la flottaison"sv, // fr
        "Ниже ватерлинии"sv, // ru
        "Unter der Wasserlinie"sv, // de
        "Abaixo da linha de água"sv, // pt
        "Sotto la linea di galleggiamento"sv, // it
        "Onder de waterlijn"sv, // nl
        "Under vannlinjen"sv, // nb
        "Under vattenlinjen"sv, // sv
        "Vesilinjan alapuolella"sv, // fi
        "水線より下"sv, // ja
        "수면 아래"sv, // ko
        "Poniżej linii wodnej"sv, // pl
        "Нижче ватерлінії"sv, // uk
        "Su hattının altında"sv, // tr
        "تحت خط الماء"sv, // ar
        "Κάτω από την ίσαλο"sv, // el
        "水线以下"sv, // zh
        "زیر خط آب"sv, // fa
        "Испод водене линије"sv, // sr
        "Pod čarou ponoru"sv, // cs
        "Sub linia de plutire"sv, // ro
        "Vízvonal alatt"sv, // hu
    },
    {
        "Boat"sv, // en
        "Barco"sv, // es
        "Bateau"sv, // fr
        "Судно"sv, // ru
        "Boot"sv, // de
        "Barco"sv, // pt
        "Barca"sv, // it
        "Boot"sv, // nl
        "Båt"sv, // nb
        "Båt"sv, // sv
        "Vene"sv, // fi
        "船"sv, // ja
        "선박"sv, // ko
        "Łódź"sv, // pl
        "Судно"sv, // uk
        "Tekne"sv, // tr
        "القارب"sv, // ar
        "Σκάφος"sv, // el
        "船舶"sv, // zh
        "قایق"sv, // fa
        "Чамац"sv, // sr
        "Loď"sv, // cs
        "Barcă"sv, // ro
        "Hajó"sv, // hu
    },
    {
        "Brazil raster"sv, // en
        "Brasil ráster"sv, // es
        "Brésil raster"sv, // fr
        "Бразилия, растр"sv, // ru
        "Brasilien Raster"sv, // de
        "Brasil raster"sv, // pt
        "Brasile raster"sv, // it
        "Brazilië raster"sv, // nl
        "Brasil raster"sv, // nb
        "Brasilien raster"sv, // sv
        "Brasilia rasteri"sv, // fi
        "ブラジルラスター"sv, // ja
        "브라질 래스터"sv, // ko
        "Brazylia raster"sv, // pl
        "Бразилія растр"sv, // uk
        "Brezilya raster"sv, // tr
        "البرازيل النقطية"sv, // ar
        "Βραζιλία ράστερ"sv, // el
        "巴西栅格"sv, // zh
        "برزیل شطرنجی"sv, // fa
        "Бразил растер"sv, // sr
        "Brazílie rastr"sv, // cs
        "Brazilia raster"sv, // ro
        "Brazília raszter"sv, // hu
    },
    {
        "Bundled coastline"sv, // en
        "Costa incluida"sv, // es
        "Côte intégrée"sv, // fr
        "Встроенная береговая линия"sv, // ru
        "Integrierte Küste"sv, // de
        "Costa incluída"sv, // pt
        "Costa integrata"sv, // it
        "Ingebouwde kustlijn"sv, // nl
        "Innebygd kyst"sv, // nb
        "Inbyggd kust"sv, // sv
        "Sisäinen rantaviiva"sv, // fi
        "内蔵海岸線"sv, // ja
        "내장 해안선"sv, // ko
        "Wbudowany brzeg"sv, // pl
        "Вбудоване узбережжя"sv, // uk
        "Yerleşik kıyı"sv, // tr
        "الساحل المدمج"sv, // ar
        "Ενσωματωμένη ακτή"sv, // el
        "内置海岸线"sv, // zh
        "ساحل داخلی نقشه"sv, // fa
        "Уграђена обала"sv, // sr
        "Vestavěné pobřeží"sv, // cs
        "Coastă inclusă"sv, // ro
        "Beépített partvonal"sv, // hu
    },
    {
        "Buoys and lighthouses"sv, // en
        "Boyas y faros"sv, // es
        "Bouées et phares"sv, // fr
        "Буи и маяки"sv, // ru
        "Tonnen und Leuchttürme"sv, // de
        "Boias e faróis"sv, // pt
        "Boe e fari"sv, // it
        "Boeien en vuurtorens"sv, // nl
        "Bøyer og fyrtårn"sv, // nb
        "Bojar och fyrar"sv, // sv
        "Poijut ja majakat"sv, // fi
        "ブイと灯台"sv, // ja
        "부표와 등대"sv, // ko
        "Boje i latarnie morskie"sv, // pl
        "Буї та маяки"sv, // uk
        "Şamandıralar ve deniz fenerleri"sv, // tr
        "العوامات والمنارات"sv, // ar
        "Σημαντήρες και φάροι"sv, // el
        "浮标和灯塔"sv, // zh
        "بویه‌ها و فانوس‌های دریایی"sv, // fa
        "Плутаче и светионици"sv, // sr
        "Bóje a majáky"sv, // cs
        "Geamanduri și faruri"sv, // ro
        "Bóják és világítótornyok"sv, // hu
    },
    {
        "Button size"sv, // en
        "Tamaño de botones"sv, // es
        "Taille des boutons"sv, // fr
        "Размер кнопок"sv, // ru
        "Größe der Tasten"sv, // de
        "Tamanho dos botões"sv, // pt
        "Dimensione pulsanti"sv, // it
        "Knopgrootte"sv, // nl
        "Knappstørrelse"sv, // nb
        "Knappstorlek"sv, // sv
        "Painikkeiden koko"sv, // fi
        "ボタンの大きさ"sv, // ja
        "버튼 크기"sv, // ko
        "Rozmiar przycisków"sv, // pl
        "Розмір кнопок"sv, // uk
        "Düğme boyutu"sv, // tr
        "حجم الأزرار"sv, // ar
        "Μέγεθος κουμπιών"sv, // el
        "按钮大小"sv, // zh
        "اندازه دکمه‌ها"sv, // fa
        "Величина дугмади"sv, // sr
        "Velikost tlačítek"sv, // cs
        "Mărimea butoanelor"sv, // ro
        "Gombok mérete"sv, // hu
    },
    {
        "Cache over quota"sv, // en
        "Caché por encima de la cuota"sv, // es
        "Quota de cache dépassé"sv, // fr
        "Превышен лимит кэша"sv, // ru
        "Cachelimit überschritten"sv, // de
        "Cota de cache excedida"sv, // pt
        "Quota cache superata"sv, // it
        "Cachelimiet overschreden"sv, // nl
        "Lagringskvote overskredet"sv, // nb
        "Cachekvot överskriden"sv, // sv
        "Välimuistiraja ylittyi"sv, // fi
        "キャッシュ上限超過"sv, // ja
        "캐시 한도 초과"sv, // ko
        "Przekroczono limit pamięci podręcznej"sv, // pl
        "Перевищено квоту кешу"sv, // uk
        "Önbellek kotası aşıldı"sv, // tr
        "تجاوز سعة التخزين المؤقت"sv, // ar
        "Υπέρβαση ορίου προσωρινής μνήμης"sv, // el
        "缓存超出配额"sv, // zh
        "عبور از سهمیه حافظه پنهان"sv, // fa
        "Прекорачена квота кеша"sv, // sr
        "Překročena kvóta mezipaměti"sv, // cs
        "Cotă cache depășită"sv, // ro
        "Gyorsítótárkvóta túllépve"sv, // hu
    },
    {
        "Caching"sv, // en
        "En caché"sv, // es
        "Mise en cache"sv, // fr
        "Кэширование"sv, // ru
        "Zwischenspeichern"sv, // de
        "Em cache"sv, // pt
        "In cache"sv, // it
        "Opslaan"sv, // nl
        "Mellomlagring"sv, // nb
        "Mellanlagring"sv, // sv
        "Välimuisti"sv, // fi
        "キャッシュ中"sv, // ja
        "캐싱 중"sv, // ko
        "Buforowanie"sv, // pl
        "Кешування"sv, // uk
        "Önbellekleme"sv, // tr
        "تخزين مؤقت"sv, // ar
        "Αποθήκευση"sv, // el
        "缓存中"sv, // zh
        "ذخیره موقت"sv, // fa
        "Кеширање"sv, // sr
        "Ukládání"sv, // cs
        "Memorare"sv, // ro
        "Gyorsítótárazás"sv, // hu
    },
    {
        "Cancel"sv, // en
        "Cancelar"sv, // es
        "Annuler"sv, // fr
        "Отмена"sv, // ru
        "Abbrechen"sv, // de
        "Cancelar"sv, // pt
        "Annulla"sv, // it
        "Annuleren"sv, // nl
        "Avbryt"sv, // nb
        "Avbryt"sv, // sv
        "Peruuta"sv, // fi
        "キャンセル"sv, // ja
        "취소"sv, // ko
        "Anuluj"sv, // pl
        "Скасувати"sv, // uk
        "İptal"sv, // tr
        "إلغاء"sv, // ar
        "Άκυρο"sv, // el
        "取消"sv, // zh
        "لغو"sv, // fa
        "Откажи"sv, // sr
        "Zrušit"sv, // cs
        "Anulare"sv, // ro
        "Mégse"sv, // hu
    },
    {
        "Center"sv, // en
        "Centro"sv, // es
        "Centre"sv, // fr
        "Центр"sv, // ru
        "Mitte"sv, // de
        "Centro"sv, // pt
        "Centro"sv, // it
        "Midden"sv, // nl
        "Midtpunkt"sv, // nb
        "Mittpunkt"sv, // sv
        "Keskipiste"sv, // fi
        "中心"sv, // ja
        "중심"sv, // ko
        "Środek"sv, // pl
        "Центр"sv, // uk
        "Merkez"sv, // tr
        "المركز"sv, // ar
        "Κέντρο"sv, // el
        "中心"sv, // zh
        "مرکز"sv, // fa
        "Центар"sv, // sr
        "Střed"sv, // cs
        "Centru"sv, // ro
        "Közép"sv, // hu
    },
    {
        "Center chart"sv, // en
        "Carta central"sv, // es
        "Carte centrale"sv, // fr
        "Карта в центре"sv, // ru
        "Karte in der Mitte"sv, // de
        "Carta central"sv, // pt
        "Carta centrale"sv, // it
        "Centrale kaart"sv, // nl
        "Kart i midten"sv, // nb
        "Centralt kort"sv, // sv
        "Keskikartta"sv, // fi
        "中央の海図"sv, // ja
        "중앙 해도"sv, // ko
        "Mapa centralna"sv, // pl
        "Карта в центрі"sv, // uk
        "Merkez harita"sv, // tr
        "خريطة المركز"sv, // ar
        "Κεντρικός χάρτης"sv, // el
        "中心海图"sv, // zh
        "نقشه مرکزی"sv, // fa
        "Средишња карта"sv, // sr
        "Mapa ve středu"sv, // cs
        "Hartă centrală"sv, // ro
        "Központi térkép"sv, // hu
    },
    {
        "Center cursor"sv, // en
        "Cursor central"sv, // es
        "Curseur central"sv, // fr
        "Центральный курсор"sv, // ru
        "Mittelcursor"sv, // de
        "Cursor central"sv, // pt
        "Cursore centrale"sv, // it
        "Middencursor"sv, // nl
        "Midtmarkør"sv, // nb
        "Mittmarkör"sv, // sv
        "Keskikohdistin"sv, // fi
        "中央カーソル"sv, // ja
        "중앙 커서"sv, // ko
        "Kursor środkowy"sv, // pl
        "Центральний курсор"sv, // uk
        "Orta imleç"sv, // tr
        "المؤشر المركزي"sv, // ar
        "Κεντρικός δείκτης"sv, // el
        "中心光标"sv, // zh
        "نشانگر مرکزی"sv, // fa
        "Средишњи курсор"sv, // sr
        "Středový kurzor"sv, // cs
        "Cursor central"sv, // ro
        "Középső kurzor"sv, // hu
    },
    {
        "Center cursor: moving..."sv, // en
        "Cursor central en movimiento…"sv, // es
        "Curseur central en mouvement…"sv, // fr
        "Курсор перемещается…"sv, // ru
        "Cursor bewegt sich…"sv, // de
        "Cursor central em movimento…"sv, // pt
        "Cursore in movimento…"sv, // it
        "Cursor beweegt…"sv, // nl
        "Markøren beveger seg…"sv, // nb
        "Markören flyttas…"sv, // sv
        "Kohdistin liikkuu…"sv, // fi
        "中央カーソル移動中…"sv, // ja
        "중앙 커서 이동 중…"sv, // ko
        "Kursor w ruchu…"sv, // pl
        "Курсор рухається…"sv, // uk
        "İmleç hareket ediyor…"sv, // tr
        "يتحرك المؤشر المركزي…"sv, // ar
        "Ο δείκτης κινείται…"sv, // el
        "中心光标移动中…"sv, // zh
        "نشانگر در حرکت است…"sv, // fa
        "Курсор се помера…"sv, // sr
        "Kurzor se pohybuje…"sv, // cs
        "Cursor în mișcare…"sv, // ro
        "A kurzor mozog…"sv, // hu
    },
    {
        "Changes take effect with Apply"sv, // en
        "Pulse Aplicar para guardar los cambios"sv, // es
        "Valider avec Appliquer"sv, // fr
        "Для сохранения нажмите «Применить»"sv, // ru
        "Mit Anwenden bestätigen"sv, // de
        "Confirme com Aplicar"sv, // pt
        "Confermare con Applica"sv, // it
        "Bevestig met Toepassen"sv, // nl
        "Bekreft med Bruk"sv, // nb
        "Bekräfta med Tillämpa"sv, // sv
        "Vahvista painamalla Käytä"sv, // fi
        "「適用」で変更を確定"sv, // ja
        "적용을 눌러 변경 사항 확인"sv, // ko
        "Potwierdź przyciskiem Zastosuj"sv, // pl
        "Підтвердьте кнопкою «Застосувати»"sv, // uk
        "Uygula ile onaylayın"sv, // tr
        "اضغط على تطبيق لتأكيد التغييرات"sv, // ar
        "Επιβεβαιώστε με Εφαρμογή"sv, // el
        "点击应用确认更改"sv, // zh
        "با اعمال تأیید کنید"sv, // fa
        "Потврдите дугметом Примени"sv, // sr
        "Potvrďte tlačítkem Použít"sv, // cs
        "Confirmați cu Aplică"sv, // ro
        "Az Alkalmaz gombbal erősítse meg"sv, // hu
    },
    {
        "Chart areas"sv, // en
        "Áreas de carta"sv, // es
        "Zones de carte"sv, // fr
        "Области карт"sv, // ru
        "Kartenflächen"sv, // de
        "Áreas da carta"sv, // pt
        "Aree della carta"sv, // it
        "Kaartvlakken"sv, // nl
        "Kartflater"sv, // nb
        "Kartytor"sv, // sv
        "Kartta-alueet"sv, // fi
        "海図領域"sv, // ja
        "해도 영역"sv, // ko
        "Obszary map"sv, // pl
        "Області карт"sv, // uk
        "Harita alanları"sv, // tr
        "مناطق الخريطة"sv, // ar
        "Περιοχές χάρτη"sv, // el
        "海图区域"sv, // zh
        "مناطق نقشه"sv, // fa
        "Области карте"sv, // sr
        "Plochy mapy"sv, // cs
        "Zone hartă"sv, // ro
        "Térképterületek"sv, // hu
    },
    {
        "Chart coverage"sv, // en
        "Cobertura de cartas"sv, // es
        "Couverture"sv, // fr
        "Покрытие карт"sv, // ru
        "Kartenabdeckung"sv, // de
        "Cobertura"sv, // pt
        "Copertura"sv, // it
        "Kaartdekking"sv, // nl
        "Kartdekning"sv, // nb
        "Karttäckning"sv, // sv
        "Karttakattavuus"sv, // fi
        "海図範囲"sv, // ja
        "해도 범위"sv, // ko
        "Pokrycie map"sv, // pl
        "Покриття карт"sv, // uk
        "Harita kapsamı"sv, // tr
        "تغطية الخرائط"sv, // ar
        "Κάλυψη χαρτών"sv, // el
        "海图覆盖"sv, // zh
        "پوشش نقشه"sv, // fa
        "Покривеност"sv, // sr
        "Pokrytí map"sv, // cs
        "Acoperire hărți"sv, // ro
        "Lefedettség"sv, // hu
    },
    {
        "Chart coverage limited"sv, // en
        "Cobertura limitada"sv, // es
        "Couverture limitée"sv, // fr
        "Покрытие ограничено"sv, // ru
        "Abdeckung begrenzt"sv, // de
        "Cobertura limitada"sv, // pt
        "Copertura limitata"sv, // it
        "Dekking beperkt"sv, // nl
        "Begrenset dekning"sv, // nb
        "Begränsad täckning"sv, // sv
        "Rajallinen kattavuus"sv, // fi
        "海図範囲制限あり"sv, // ja
        "해도 범위 제한"sv, // ko
        "Ograniczone pokrycie"sv, // pl
        "Обмежене покриття"sv, // uk
        "Kapsam sınırlı"sv, // tr
        "التغطية محدودة"sv, // ar
        "Περιορισμένη κάλυψη"sv, // el
        "海图覆盖受限"sv, // zh
        "پوشش محدود"sv, // fa
        "Ограничена покривеност"sv, // sr
        "Omezené pokrytí"sv, // cs
        "Acoperire limitată"sv, // ro
        "Korlátozott lefedettség"sv, // hu
    },
    {
        "Chart depths"sv, // en
        "Profundidades de carta"sv, // es
        "Profondeurs de carte"sv, // fr
        "Глубины карты"sv, // ru
        "Kartentiefen"sv, // de
        "Profundidades da carta"sv, // pt
        "Profondità carta"sv, // it
        "Kaartdiepten"sv, // nl
        "Kartdybder"sv, // nb
        "Kartdjup"sv, // sv
        "Karttasyvyydet"sv, // fi
        "海図水深"sv, // ja
        "해도 수심"sv, // ko
        "Głębokości mapy"sv, // pl
        "Глибини карти"sv, // uk
        "Harita derinlikleri"sv, // tr
        "أعماق الخريطة"sv, // ar
        "Βάθη χάρτη"sv, // el
        "海图水深"sv, // zh
        "عمق‌های نقشه"sv, // fa
        "Дубине карте"sv, // sr
        "Hloubky mapy"sv, // cs
        "Adâncimi hartă"sv, // ro
        "Térképi mélységek"sv, // hu
    },
    {
        "Chart keys"sv, // en
        "Teclas de cartas"sv, // es
        "Touches de cartes"sv, // fr
        "Клавиши карт"sv, // ru
        "Kartentasten"sv, // de
        "Teclas de cartas"sv, // pt
        "Tasti delle carte"sv, // it
        "Kaarttoetsen"sv, // nl
        "Kartknapper"sv, // nb
        "Kortknappar"sv, // sv
        "Karttanäppäimet"sv, // fi
        "海図キー"sv, // ja
        "해도 키"sv, // ko
        "Klawisze map"sv, // pl
        "Клавіші карт"sv, // uk
        "Harita tuşları"sv, // tr
        "مفاتيح الخرائط"sv, // ar
        "Πλήκτρα χαρτών"sv, // el
        "海图键"sv, // zh
        "کلیدهای نقشه"sv, // fa
        "Тастери карата"sv, // sr
        "Klávesy map"sv, // cs
        "Taste hărți"sv, // ro
        "Térképgombok"sv, // hu
    },
    {
        "Chart loading failed"sv, // en
        "Error al cargar cartas"sv, // es
        "Échec du chargement"sv, // fr
        "Ошибка загрузки карт"sv, // ru
        "Kartenladen fehlgeschlagen"sv, // de
        "Falha ao carregar cartas"sv, // pt
        "Errore caricamento carte"sv, // it
        "Laden mislukt"sv, // nl
        "Kartlasting feilet"sv, // nb
        "Inläsningen misslyckades"sv, // sv
        "Karttojen lataus epäonnistui"sv, // fi
        "海図の読込失敗"sv, // ja
        "해도 로드 실패"sv, // ko
        "Błąd ładowania map"sv, // pl
        "Помилка завантаження"sv, // uk
        "Harita yüklenemedi"sv, // tr
        "فشل تحميل الخرائط"sv, // ar
        "Αποτυχία φόρτωσης"sv, // el
        "海图加载失败"sv, // zh
        "خطای بارگذاری نقشه‌ها"sv, // fa
        "Грешка учитавања"sv, // sr
        "Chyba načítání map"sv, // cs
        "Eroare încărcare hărți"sv, // ro
        "Betöltési hiba"sv, // hu
    },
    {
        "Chart memory"sv, // en
        "Memoria de cartas"sv, // es
        "Mémoire des cartes"sv, // fr
        "Память карт"sv, // ru
        "Kartenspeicher"sv, // de
        "Memória das cartas"sv, // pt
        "Memoria carte"sv, // it
        "Kaartgeheugen"sv, // nl
        "Kartminne"sv, // nb
        "Kartminne"sv, // sv
        "Karttamuisti"sv, // fi
        "海図メモリ"sv, // ja
        "해도 메모리"sv, // ko
        "Pamięć map"sv, // pl
        "Пам’ять карт"sv, // uk
        "Harita belleği"sv, // tr
        "ذاكرة الخرائط"sv, // ar
        "Μνήμη χαρτών"sv, // el
        "海图内存"sv, // zh
        "حافظه نقشه"sv, // fa
        "Меморија карата"sv, // sr
        "Paměť map"sv, // cs
        "Memorie hărți"sv, // ro
        "Térképmemória"sv, // hu
    },
    {
        "Chart packs"sv, // en
        "Paquetes de cartas"sv, // es
        "Lots de cartes"sv, // fr
        "Наборы карт"sv, // ru
        "Kartenpakete"sv, // de
        "Pacotes de cartas"sv, // pt
        "Pacchetti di carte"sv, // it
        "Kaartpakketten"sv, // nl
        "Kartpakker"sv, // nb
        "Kortpaket"sv, // sv
        "Karttapaketit"sv, // fi
        "海図パック"sv, // ja
        "해도 팩"sv, // ko
        "Pakiety map"sv, // pl
        "Набори карт"sv, // uk
        "Harita paketleri"sv, // tr
        "حزم الخرائط"sv, // ar
        "Πακέτα χαρτών"sv, // el
        "海图包"sv, // zh
        "بسته‌های نقشه"sv, // fa
        "Пакети карата"sv, // sr
        "Balíčky map"sv, // cs
        "Pachete de hărți"sv, // ro
        "Térképcsomagok"sv, // hu
    },
    {
        "Chart plane"sv, // en
        "Plano de carta"sv, // es
        "Plan de carte"sv, // fr
        "Плоскость карты"sv, // ru
        "Kartenebene"sv, // de
        "Plano da carta"sv, // pt
        "Piano carta"sv, // it
        "Kaartvlak"sv, // nl
        "Kartplan"sv, // nb
        "Kartplan"sv, // sv
        "Karttataso"sv, // fi
        "海図面"sv, // ja
        "해도 평면"sv, // ko
        "Płaszczyzna mapy"sv, // pl
        "Площина карти"sv, // uk
        "Harita düzlemi"sv, // tr
        "مستوى الخريطة"sv, // ar
        "Επίπεδο χάρτη"sv, // el
        "海图平面"sv, // zh
        "صفحه نقشه"sv, // fa
        "Раван карте"sv, // sr
        "Rovina mapy"sv, // cs
        "Planul hărții"sv, // ro
        "Térképsík"sv, // hu
    },
    {
        "Chart symbol size"sv, // en
        "Tamaño de símbolos"sv, // es
        "Taille des symboles"sv, // fr
        "Размер знаков карты"sv, // ru
        "Größe der Kartensymbole"sv, // de
        "Tamanho dos símbolos"sv, // pt
        "Dimensione simboli"sv, // it
        "Grootte kaartsymbolen"sv, // nl
        "Størrelse på kartsymboler"sv, // nb
        "Storlek på kartsymboler"sv, // sv
        "Karttamerkkien koko"sv, // fi
        "海図記号の大きさ"sv, // ja
        "해도 기호 크기"sv, // ko
        "Rozmiar symboli"sv, // pl
        "Розмір знаків карти"sv, // uk
        "Harita simgesi boyutu"sv, // tr
        "حجم رموز الخريطة"sv, // ar
        "Μέγεθος συμβόλων"sv, // el
        "海图符号大小"sv, // zh
        "اندازه نمادهای نقشه"sv, // fa
        "Величина симбола карте"sv, // sr
        "Velikost značek mapy"sv, // cs
        "Mărimea simbolurilor"sv, // ro
        "Térképjelek mérete"sv, // hu
    },
    {
        "Chart symbols"sv, // en
        "Símbolos"sv, // es
        "Symboles"sv, // fr
        "Условные знаки"sv, // ru
        "Kartensymbole"sv, // de
        "Símbolos"sv, // pt
        "Simboli"sv, // it
        "Kaartsymbolen"sv, // nl
        "Kartsymboler"sv, // nb
        "Kartsymboler"sv, // sv
        "Karttamerkit"sv, // fi
        "海図記号"sv, // ja
        "해도 기호"sv, // ko
        "Symbole"sv, // pl
        "Умовні знаки"sv, // uk
        "Harita simgeleri"sv, // tr
        "رموز الخريطة"sv, // ar
        "Σύμβολα"sv, // el
        "海图符号"sv, // zh
        "نمادهای نقشه"sv, // fa
        "Симболи карте"sv, // sr
        "Značky mapy"sv, // cs
        "Simboluri"sv, // ro
        "Térképjelek"sv, // hu
    },
    {
        "Chart warning"sv, // en
        "Aviso de carta"sv, // es
        "Avertissement carte"sv, // fr
        "Предупреждение карты"sv, // ru
        "Kartenwarnung"sv, // de
        "Aviso da carta"sv, // pt
        "Avviso carta"sv, // it
        "Kaartwaarschuwing"sv, // nl
        "Kartvarsel"sv, // nb
        "Sjökortsvarning"sv, // 
        "Karttavaroitus"sv, // fi
        "海図の警告"sv, // ja
        "해도 경고"sv, // ko
        "Ostrzeżenie mapy"sv, // pl
        "Попередження карти"sv, // uk
        "Harita uyarısı"sv, // tr
        "تحذير الخريطة"sv, // ar
        "Προειδοποίηση χάρτη"sv, // el
        "海图警告"sv, // zh
        "هشدار نقشه"sv, // fa
        "Упозорење карте"sv, // sr
        "Varování mapy"sv, // cs
        "Avertisment hartă"sv, // ro
        "Térképfigyelmeztetés"sv, // hu
    },
    {
        "Charts"sv, // en
        "Cartas"sv, // es
        "Cartes"sv, // fr
        "Карты"sv, // ru
        "Karten"sv, // de
        "Cartas"sv, // pt
        "Carte"sv, // it
        "Kaarten"sv, // nl
        "Kart"sv, // nb
        "Sjökort"sv, // sv
        "Kartat"sv, // fi
        "海図"sv, // ja
        "해도"sv, // ko
        "Mapy"sv, // pl
        "Карти"sv, // uk
        "Haritalar"sv, // tr
        "الخرائط"sv, // ar
        "Χάρτες"sv, // el
        "海图"sv, // zh
        "نقشه‌ها"sv, // fa
        "Карте"sv, // sr
        "Mapy"sv, // cs
        "Hărți"sv, // ro
        "Térképek"sv, // hu
    },
    {
        "Charts off"sv, // en
        "Cartas desactivadas"sv, // es
        "Cartes désactivées"sv, // fr
        "Карты отключены"sv, // ru
        "Karten aus"sv, // de
        "Cartas desligadas"sv, // pt
        "Carte disattivate"sv, // it
        "Kaarten uit"sv, // nl
        "Kart av"sv, // nb
        "Sjökort av"sv, // sv
        "Kartat pois"sv, // fi
        "海図オフ"sv, // ja
        "해도 끔"sv, // ko
        "Mapy wył."sv, // pl
        "Карти вимкнено"sv, // uk
        "Haritalar kapalı"sv, // tr
        "الخرائط مغلقة"sv, // ar
        "Χάρτες εκτός"sv, // el
        "海图关闭"sv, // zh
        "نقشه خاموش"sv, // fa
        "Карте искључене"sv, // sr
        "Mapy vypnuty"sv, // cs
        "Hărți oprite"sv, // ro
        "Térképek ki"sv, // hu
    },
    {
        "Clear"sv, // en
        "Borrar"sv, // es
        "Effacer"sv, // fr
        "Очистить"sv, // ru
        "Löschen"sv, // de
        "Limpar"sv, // pt
        "Cancella"sv, // it
        "Wissen"sv, // nl
        "Tøm"sv, // nb
        "Rensa"sv, // sv
        "Tyhjennä"sv, // fi
        "クリア"sv, // ja
        "지우기"sv, // ko
        "Wyczyść"sv, // pl
        "Очистити"sv, // uk
        "Temizle"sv, // tr
        "مسح"sv, // ar
        "Καθαρισμός"sv, // el
        "清除"sv, // zh
        "پاک کردن"sv, // fa
        "Обриши"sv, // sr
        "Vymazat"sv, // cs
        "Șterge"sv, // ro
        "Törlés"sv, // hu
    },
    {
        "Close"sv, // en
        "Cerrar"sv, // es
        "Fermer"sv, // fr
        "Закрыть"sv, // ru
        "Schließen"sv, // de
        "Fechar"sv, // pt
        "Chiudi"sv, // it
        "Sluiten"sv, // nl
        "Lukk"sv, // nb
        "Stäng"sv, // sv
        "Sulje"sv, // fi
        "閉じる"sv, // ja
        "닫기"sv, // ko
        "Zamknij"sv, // pl
        "Закрити"sv, // uk
        "Kapat"sv, // tr
        "إغلاق"sv, // ar
        "Κλείσιμο"sv, // el
        "关闭"sv, // zh
        "بستن"sv, // fa
        "Затвори"sv, // sr
        "Zavřít"sv, // cs
        "Închide"sv, // ro
        "Bezár"sv, // hu
    },
    {
        "Colors"sv, // en
        "Colores"sv, // es
        "Couleurs"sv, // fr
        "Цвета"sv, // ru
        "Farben"sv, // de
        "Cores"sv, // pt
        "Colori"sv, // it
        "Kleuren"sv, // nl
        "Farger"sv, // nb
        "Färger"sv, // sv
        "Värit"sv, // fi
        "配色"sv, // ja
        "색상"sv, // ko
        "Kolory"sv, // pl
        "Кольори"sv, // uk
        "Renkler"sv, // tr
        "الألوان"sv, // ar
        "Χρώματα"sv, // el
        "配色"sv, // zh
        "رنگ‌ها"sv, // fa
        "Боје"sv, // sr
        "Barvy"sv, // cs
        "Culori"sv, // ro
        "Színek"sv, // hu
    },
    {
        "Compass"sv, // en
        "Compás"sv, // es
        "Compas"sv, // fr
        "Компас"sv, // ru
        "Kompass"sv, // de
        "Bússola"sv, // pt
        "Bussola"sv, // it
        "Kompas"sv, // nl
        "Kompass"sv, // nb
        "Kompass"sv, // sv
        "Kompassi"sv, // fi
        "コンパス"sv, // ja
        "나침반"sv, // ko
        "Kompas"sv, // pl
        "Компас"sv, // uk
        "Pusula"sv, // tr
        "البوصلة"sv, // ar
        "Πυξίδα"sv, // el
        "罗盘"sv, // zh
        "قطب‌نما"sv, // fa
        "Компас"sv, // sr
        "Kompas"sv, // cs
        "Busolă"sv, // ro
        "Iránytű"sv, // hu
    },
    {
        "Constant heading"sv, // en
        "Rumbo constante"sv, // es
        "Cap constant"sv, // fr
        "Постоянный курс"sv, // ru
        "Konstanter Kurs"sv, // de
        "Rumo constante"sv, // pt
        "Rotta costante"sv, // it
        "Constante koers"sv, // nl
        "Konstant kurs"sv, // nb
        "Konstant kurs"sv, // sv
        "Vakiosuunta"sv, // fi
        "一定針路"sv, // ja
        "일정 침로"sv, // ko
        "Stały kurs"sv, // pl
        "Сталий курс"sv, // uk
        "Sabit rota"sv, // tr
        "اتجاه ثابت"sv, // ar
        "Σταθερή πορεία"sv, // el
        "恒定航向"sv, // zh
        "سمت ثابت"sv, // fa
        "Сталан курс"sv, // sr
        "Stálý kurz"sv, // cs
        "Drum constant"sv, // ro
        "Állandó irány"sv, // hu
    },
    {
        "Contours"sv, // en
        "Isóbatas"sv, // es
        "Isobathes"sv, // fr
        "Изобаты"sv, // ru
        "Tiefenlinien"sv, // de
        "Isóbatas"sv, // pt
        "Isobate"sv, // it
        "Dieptelijnen"sv, // nl
        "Dybdekurver"sv, // nb
        "Djupkurvor"sv, // sv
        "Syvyyskäyrät"sv, // fi
        "等深線"sv, // ja
        "등심선"sv, // ko
        "Izobaty"sv, // pl
        "Ізобати"sv, // uk
        "Eş derinlik eğrileri"sv, // tr
        "خطوط العمق"sv, // ar
        "Ισοβαθείς"sv, // el
        "等深线"sv, // zh
        "خطوط هم‌عمق"sv, // fa
        "Изобате"sv, // sr
        "Izobaty"sv, // cs
        "Izobate"sv, // ro
        "Mélységvonalak"sv, // hu
    },
    {
        "Coordinate grid"sv, // en
        "Cuadrícula de coordenadas"sv, // es
        "Grille de coordonnées"sv, // fr
        "Сетка координат"sv, // ru
        "Koordinatengitter"sv, // de
        "Grade de coordenadas"sv, // pt
        "Griglia di coordinate"sv, // it
        "Coördinatenraster"sv, // nl
        "Koordinatnett"sv, // nb
        "Koordinatnät"sv, // sv
        "Koordinaattiverkko"sv, // fi
        "経緯度線"sv, // ja
        "좌표 격자"sv, // ko
        "Siatka współrzędnych"sv, // pl
        "Сітка координат"sv, // uk
        "Koordinat ızgarası"sv, // tr
        "شبكة الإحداثيات"sv, // ar
        "Πλέγμα συντεταγμένων"sv, // el
        "经纬网"sv, // zh
        "شبکهٔ مختصات"sv, // fa
        "Координатна мрежа"sv, // sr
        "Souřadnicová síť"sv, // cs
        "Grilă de coordonate"sv, // ro
        "Koordináta-háló"sv, // hu
    },
    {
        "Coverage"sv, // en
        "Cobertura"sv, // es
        "Couverture"sv, // fr
        "Покрытие"sv, // ru
        "Abdeckung"sv, // de
        "Cobertura"sv, // pt
        "Copertura"sv, // it
        "Dekking"sv, // nl
        "Dekning"sv, // nb
        "Täckning"sv, // sv
        "Kattavuus"sv, // fi
        "範囲"sv, // ja
        "범위"sv, // ko
        "Pokrycie"sv, // pl
        "Покриття"sv, // uk
        "Kapsam"sv, // tr
        "التغطية"sv, // ar
        "Κάλυψη"sv, // el
        "覆盖范围"sv, // zh
        "پوشش"sv, // fa
        "Покривеност"sv, // sr
        "Pokrytí"sv, // cs
        "Acoperire"sv, // ro
        "Lefedettség"sv, // hu
    },
    {
        "Current stations"sv, // en
        "Estaciones de corriente"sv, // es
        "Stations de courant"sv, // fr
        "Посты течений"sv, // ru
        "Strömungsstationen"sv, // de
        "Estações de corrente"sv, // pt
        "Stazioni di corrente"sv, // it
        "Stroomstations"sv, // nl
        "Strømstasjoner"sv, // nb
        "Strömstationer"sv, // sv
        "Virtausasemat"sv, // fi
        "潮流観測所"sv, // ja
        "조류 관측소"sv, // ko
        "Stacje prądów"sv, // pl
        "Пости течій"sv, // uk
        "Akıntı istasyonları"sv, // tr
        "محطات التيار"sv, // ar
        "Σταθμοί ρευμάτων"sv, // el
        "潮流站"sv, // zh
        "ایستگاه‌های جریان"sv, // fa
        "Станице струја"sv, // sr
        "Stanice proudů"sv, // cs
        "Stații de curenți"sv, // ro
        "Áramlásmérő állomások"sv, // hu
    },
    {
        "Cursor"sv, // en
        "Cursor"sv, // es
        "Curseur"sv, // fr
        "Курсор"sv, // ru
        "Cursor"sv, // de
        "Cursor"sv, // pt
        "Cursore"sv, // it
        "Cursor"sv, // nl
        "Markør"sv, // nb
        "Markör"sv, // sv
        "Kohdistin"sv, // fi
        "カーソル"sv, // ja
        "커서"sv, // ko
        "Kursor"sv, // pl
        "Курсор"sv, // uk
        "İmleç"sv, // tr
        "المؤشر"sv, // ar
        "Δείκτης"sv, // el
        "光标"sv, // zh
        "نشانگر"sv, // fa
        "Курсор"sv, // sr
        "Kurzor"sv, // cs
        "Cursor"sv, // ro
        "Kurzor"sv, // hu
    },
    {
        "Day"sv, // en
        "Día"sv, // es
        "Jour"sv, // fr
        "День"sv, // ru
        "Tag"sv, // de
        "Dia"sv, // pt
        "Giorno"sv, // it
        "Dag"sv, // nl
        "Dag"sv, // nb
        "Dag"sv, // sv
        "Päivä"sv, // fi
        "昼"sv, // ja
        "주간"sv, // ko
        "Dzień"sv, // pl
        "День"sv, // uk
        "Gündüz"sv, // tr
        "نهار"sv, // ar
        "Ημέρα"sv, // el
        "白天"sv, // zh
        "روز"sv, // fa
        "Дан"sv, // sr
        "Den"sv, // cs
        "Zi"sv, // ro
        "Nappal"sv, // hu
    },
    {
        "Depth soundings"sv, // en
        "Sondas"sv, // es
        "Sondes"sv, // fr
        "Отметки глубин"sv, // ru
        "Tiefenzahlen"sv, // de
        "Sondagens"sv, // pt
        "Scandagli"sv, // it
        "Dieptecijfers"sv, // nl
        "Dybdetall"sv, // nb
        "Djupsiffror"sv, // sv
        "Syvyysluvut"sv, // fi
        "水深値"sv, // ja
        "수심값"sv, // ko
        "Głębokości"sv, // pl
        "Позначки глибин"sv, // uk
        "Derinlik değerleri"sv, // tr
        "قياسات العمق"sv, // ar
        "Βυθομετρήσεις"sv, // el
        "水深点"sv, // zh
        "عمق‌ها"sv, // fa
        "Дубине"sv, // sr
        "Hloubky"sv, // cs
        "Sondaje"sv, // ro
        "Mélységadatok"sv, // hu
    },
    {
        "Depths in"sv, // en
        "Profundidades en"sv, // es
        "Profondeurs en"sv, // fr
        "Глубины в"sv, // ru
        "Tiefen in"sv, // de
        "Profundidades em"sv, // pt
        "Profondità in"sv, // it
        "Diepten in"sv, // nl
        "Dybder i"sv, // nb
        "Djup i"sv, // sv
        "Syvyysyksikkö"sv, // fi
        "水深単位"sv, // ja
        "수심 단위"sv, // ko
        "Głębokości w"sv, // pl
        "Глибини в"sv, // uk
        "Derinlik birimi"sv, // tr
        "وحدة العمق"sv, // ar
        "Βάθη σε"sv, // el
        "水深单位"sv, // zh
        "واحد عمق"sv, // fa
        "Дубине у"sv, // sr
        "Hloubky v"sv, // cs
        "Adâncimi în"sv, // ro
        "Mélységegység"sv, // hu
    },
    {
        "Depths unknown"sv, // en
        "Profundidad desconocida"sv, // es
        "Profondeurs inconnues"sv, // fr
        "Глубины неизвестны"sv, // ru
        "Tiefen unbekannt"sv, // de
        "Profundidades desconhecidas"sv, // pt
        "Profondità sconosciute"sv, // it
        "Diepten onbekend"sv, // nl
        "Ukjente dybder"sv, // nb
        "Okända djup"sv, // sv
        "Syvyydet tuntemattomia"sv, // fi
        "水深不明"sv, // ja
        "수심 미상"sv, // ko
        "Głębokości nieznane"sv, // pl
        "Глибини невідомі"sv, // uk
        "Derinlik bilinmiyor"sv, // tr
        "الأعماق مجهولة"sv, // ar
        "Άγνωστα βάθη"sv, // el
        "水深未知"sv, // zh
        "عمق نامشخص"sv, // fa
        "Дубине непознате"sv, // sr
        "Neznámé hloubky"sv, // cs
        "Adâncimi necunoscute"sv, // ro
        "Ismeretlen mélység"sv, // hu
    },
    {
        "Detail"sv, // en
        "Detalle"sv, // es
        "Détail"sv, // fr
        "Детализация"sv, // ru
        "Detailgrad"sv, // de
        "Detalhe"sv, // pt
        "Dettaglio"sv, // it
        "Detail"sv, // nl
        "Detaljer"sv, // nb
        "Detaljnivå"sv, // sv
        "Tarkkuus"sv, // fi
        "詳細度"sv, // ja
        "상세도"sv, // ko
        "Szczegółowość"sv, // pl
        "Деталізація"sv, // uk
        "Ayrıntı"sv, // tr
        "التفاصيل"sv, // ar
        "Λεπτομέρεια"sv, // el
        "详细程度"sv, // zh
        "جزئیات"sv, // fa
        "Детаљност"sv, // sr
        "Podrobnost"sv, // cs
        "Detaliu"sv, // ro
        "Részletesség"sv, // hu
    },
    {
        "Details"sv, // en
        "Detalles"sv, // es
        "Détails"sv, // fr
        "Сведения"sv, // ru
        "Details"sv, // de
        "Detalhes"sv, // pt
        "Dettagli"sv, // it
        "Details"sv, // nl
        "Detaljer"sv, // nb
        "Detaljer"sv, // sv
        "Tiedot"sv, // fi
        "詳細"sv, // ja
        "상세 정보"sv, // ko
        "Szczegóły"sv, // pl
        "Деталі"sv, // uk
        "Ayrıntılar"sv, // tr
        "التفاصيل"sv, // ar
        "Λεπτομέρειες"sv, // el
        "详情"sv, // zh
        "جزئیات"sv, // fa
        "Детаљи"sv, // sr
        "Podrobnosti"sv, // cs
        "Detalii"sv, // ro
        "Részletek"sv, // hu
    },
    {
        "Draft"sv, // en
        "Borrador"sv, // es
        "Ébauche"sv, // fr
        "Черновик"sv, // ru
        "Entwurf"sv, // de
        "Rascunho"sv, // pt
        "Bozza"sv, // it
        "Concept"sv, // nl
        "Utkast"sv, // nb
        "Utkast"sv, // sv
        "Luonnos"sv, // fi
        "概略"sv, // ja
        "초안"sv, // ko
        "Szkic"sv, // pl
        "Чернетка"sv, // uk
        "Taslak"sv, // tr
        "مسودة"sv, // ar
        "Πρόχειρο"sv, // el
        "草图"sv, // zh
        "پیش‌نویس"sv, // fa
        "Нацрт"sv, // sr
        "Návrh"sv, // cs
        "Schiță"sv, // ro
        "Vázlat"sv, // hu
    },
    {
        "Dusk"sv, // en
        "Ocaso"sv, // es
        "Crépuscule"sv, // fr
        "Сумерки"sv, // ru
        "Dämmerung"sv, // de
        "Crepúsculo"sv, // pt
        "Crepuscolo"sv, // it
        "Schemer"sv, // nl
        "Skumring"sv, // nb
        "Skymning"sv, // sv
        "Hämärä"sv, // fi
        "夕暮れ"sv, // ja
        "황혼"sv, // ko
        "Zmierzch"sv, // pl
        "Сутінки"sv, // uk
        "Alacakaranlık"sv, // tr
        "شفق"sv, // ar
        "Σούρουπο"sv, // el
        "黄昏"sv, // zh
        "گرگ‌ومیش"sv, // fa
        "Сумрак"sv, // sr
        "Soumrak"sv, // cs
        "Amurg"sv, // ro
        "Alkony"sv, // hu
    },
    {
        "ENC selected"sv, // en
        "ENC seleccionada"sv, // es
        "ENC sélectionnée"sv, // fr
        "Выбрана ENC"sv, // ru
        "ENC ausgewählt"sv, // de
        "ENC selecionada"sv, // pt
        "ENC selezionata"sv, // it
        "ENC gekozen"sv, // nl
        "ENC valgt"sv, // nb
        "ENC valt"sv, // sv
        "ENC valittu"sv, // fi
        "ENC 選択中"sv, // ja
        "ENC 선택됨"sv, // ko
        "Wybrano ENC"sv, // pl
        "Вибрано ENC"sv, // uk
        "ENC seçildi"sv, // tr
        "تم اختيار ENC"sv, // ar
        "Επιλέχθηκε ENC"sv, // el
        "已选择 ENC"sv, // zh
        "ENC انتخاب شد"sv, // fa
        "Изабран ENC"sv, // sr
        "Vybrána ENC"sv, // cs
        "ENC selectată"sv, // ro
        "ENC kiválasztva"sv, // hu
    },
    {
        "EXTREME OVERZOOM"sv, // en
        "ZOOM EXTREMO"sv, // es
        "SURZOOM EXTRÊME"sv, // fr
        "КРАЙНЕЕ УВЕЛИЧЕНИЕ"sv, // ru
        "EXTREMER ÜBERZOOM"sv, // de
        "ZOOM EXTREMO"sv, // pt
        "ZOOM ESTREMO"sv, // it
        "EXTREME OVERZOOM"sv, // nl
        "EKSTREM OVERZOOM"sv, // nb
        "EXTREM ÖVERZOOM"sv, // sv
        "ÄÄRIMMÄINEN SUURENNUS"sv, // fi
        "極端な過拡大"sv, // ja
        "극심한 과대 확대"sv, // ko
        "SKRAJNE POWIĘKSZENIE"sv, // pl
        "НАДМІРНЕ ЗБІЛЬШЕННЯ!"sv, // uk
        "ÇOK AŞIRI BÜYÜTME"sv, // tr
        "تكبير مفرط جدًا"sv, // ar
        "ΑΚΡΑΙΑ ΜΕΓΕΘΥΝΣΗ"sv, // el
        "极度放大"sv, // zh
        "بزرگنمایی بسیار زیاد"sv, // fa
        "КРАЈЊЕ УВЕЋАЊЕ"sv, // sr
        "EXTRÉMNÍ ZVĚTŠENÍ"sv, // cs
        "MĂRIRE EXTREMĂ"sv, // ro
        "EXTRÉM NAGYÍTÁS"sv, // hu
    },
    {
        "Edition"sv, // en
        "Edición"sv, // es
        "Édition"sv, // fr
        "Издание"sv, // ru
        "Ausgabe"sv, // de
        "Edição"sv, // pt
        "Edizione"sv, // it
        "Editie"sv, // nl
        "Utgave"sv, // nb
        "Utgåva"sv, // sv
        "Painos"sv, // fi
        "版"sv, // ja
        "판"sv, // ko
        "Wydanie"sv, // pl
        "Видання"sv, // uk
        "Baskı"sv, // tr
        "الطبعة"sv, // ar
        "Έκδοση"sv, // el
        "版本"sv, // zh
        "ویرایش"sv, // fa
        "Издање"sv, // sr
        "Vydání"sv, // cs
        "Ediție"sv, // ro
        "Kiadás"sv, // hu
    },
    {
        "Effective"sv, // en
        "Efectivo"sv, // es
        "Effectif"sv, // fr
        "Действует"sv, // ru
        "Wirksam"sv, // de
        "Efetivo"sv, // pt
        "Effettivo"sv, // it
        "Actief"sv, // nl
        "Gjeldende"sv, // nb
        "Gällande"sv, // sv
        "Voimassa"sv, // fi
        "適用値"sv, // ja
        "적용"sv, // ko
        "Aktywne"sv, // pl
        "Діє"sv, // uk
        "Geçerli"sv, // tr
        "الفعلي"sv, // ar
        "Ισχύει"sv, // el
        "生效值"sv, // zh
        "فعال"sv, // fa
        "Важи"sv, // sr
        "Platné"sv, // cs
        "Efectiv"sv, // ro
        "Érvényes"sv, // hu
    },
    {
        "End"sv, // en
        "Terminar"sv, // es
        "Terminer"sv, // fr
        "Завершить"sv, // ru
        "Beenden"sv, // de
        "Terminar"sv, // pt
        "Termina"sv, // it
        "Beëindigen"sv, // nl
        "Avslutt"sv, // nb
        "Avsluta"sv, // sv
        "Lopeta"sv, // fi
        "終了"sv, // ja
        "종료"sv, // ko
        "Zakończ"sv, // pl
        "Завершити"sv, // uk
        "Bitir"sv, // tr
        "إنهاء"sv, // ar
        "Τέλος"sv, // el
        "结束"sv, // zh
        "پایان"sv, // fa
        "Заврши"sv, // sr
        "Ukončit"sv, // cs
        "Încheie"sv, // ro
        "Befejezés"sv, // hu
    },
    {
        "End and delete the mark?"sv, // en
        "¿Terminar y borrar la marca?"sv, // es
        "Terminer et effacer la marque ?"sv, // fr
        "Завершить и удалить метку?"sv, // ru
        "Beenden und Marke löschen?"sv, // de
        "Terminar e apagar a marca?"sv, // pt
        "Terminare ed eliminare il segno?"sv, // it
        "Beëindigen en markering wissen?"sv, // nl
        "Avslutte og slette merket?"sv, // nb
        "Avsluta och ta bort märket?"sv, // sv
        "Lopeta ja poista merkki?"sv, // fi
        "終了してマークを削除しますか？"sv, // ja
        "종료하고 표시를 삭제할까요?"sv, // ko
        "Zakończyć i usunąć znak?"sv, // pl
        "Завершити й видалити мітку?"sv, // uk
        "Bitirip işaret silinsin mi?"sv, // tr
        "إنهاء وحذف العلامة؟"sv, // ar
        "Τέλος και διαγραφή σημείου;"sv, // el
        "结束并删除标记？"sv, // zh
        "پایان و حذف نشانه؟"sv, // fa
        "Завршити и обрисати ознаку?"sv, // sr
        "Ukončit a smazat značku?"sv, // cs
        "Încheiați și ștergeți marcajul?"sv, // ro
        "Befejezi és törli a jelet?"sv, // hu
    },
    {
        "Exit"sv, // en
        "Salir"sv, // es
        "Quitter"sv, // fr
        "Выход"sv, // ru
        "Beenden"sv, // de
        "Sair"sv, // pt
        "Esci"sv, // it
        "Afsluiten"sv, // nl
        "Avslutt"sv, // nb
        "Avsluta"sv, // sv
        "Lopeta"sv, // fi
        "終了"sv, // ja
        "종료"sv, // ko
        "Zakończ"sv, // pl
        "Вихід"sv, // uk
        "Çıkış"sv, // tr
        "خروج"sv, // ar
        "Έξοδος"sv, // el
        "退出"sv, // zh
        "خروج"sv, // fa
        "Излаз"sv, // sr
        "Ukončit"sv, // cs
        "Ieșire"sv, // ro
        "Kilépés"sv, // hu
    },
    {
        "FATHOMS"sv, // en
        "BRAZAS"sv, // es
        "BRASSES"sv, // fr
        "САЖЕНИ"sv, // ru
        "FADEN"sv, // de
        "BRAÇAS"sv, // pt
        "BRACCIA"sv, // it
        "VADEM"sv, // nl
        "FAVNER"sv, // nb
        "FAMNAR"sv, // sv
        "SYLET"sv, // fi
        "ファゾム"sv, // ja
        "패덤"sv, // ko
        "SĄŻNIE"sv, // pl
        "САЖНІ"sv, // uk
        "KULAÇ"sv, // tr
        "قامات"sv, // ar
        "ΟΡΓΙΕΣ"sv, // el
        "英寻"sv, // zh
        "فاتوم"sv, // fa
        "ХВАТИ"sv, // sr
        "SÁHY"sv, // cs
        "BRAȚE"sv, // ro
        "ÖL"sv, // hu
    },
    {
        "FEET"sv, // en
        "PIES"sv, // es
        "PIEDS"sv, // fr
        "ФУТЫ"sv, // ru
        "FUSS"sv, // de
        "PÉS"sv, // pt
        "PIEDI"sv, // it
        "VOET"sv, // nl
        "FOT"sv, // nb
        "FOT"sv, // sv
        "JALAT"sv, // fi
        "フィート"sv, // ja
        "피트"sv, // ko
        "STOPY"sv, // pl
        "ФУТИ"sv, // uk
        "AYAK"sv, // tr
        "أقدام"sv, // ar
        "ΠΟΔΙΑ"sv, // el
        "英尺"sv, // zh
        "فوت"sv, // fa
        "СТОПЕ"sv, // sr
        "STOPY"sv, // cs
        "PICIOARE"sv, // ro
        "LÁB"sv, // hu
    },
    {
        "Filtered"sv, // en
        "Filtrado"sv, // es
        "Filtré"sv, // fr
        "Фильтр"sv, // ru
        "Gefiltert"sv, // de
        "Filtrado"sv, // pt
        "Filtrato"sv, // it
        "Gefilterd"sv, // nl
        "Filtrert"sv, // nb
        "Filtrerat"sv, // sv
        "Suodatettu"sv, // fi
        "絞り込み"sv, // ja
        "필터 적용"sv, // ko
        "Filtr"sv, // pl
        "Фільтр"sv, // uk
        "Filtreli"sv, // tr
        "تصفية"sv, // ar
        "Φίλτρο"sv, // el
        "已筛选"sv, // zh
        "فیلتر شده"sv, // fa
        "Филтер"sv, // sr
        "Filtrováno"sv, // cs
        "Filtrat"sv, // ro
        "Szűrt"sv, // hu
    },
    {
        "Filtering disables composite chart images"sv, // en
        "El filtro desactiva las imágenes compuestas"sv, // es
        "Le filtre désactive les images composites"sv, // fr
        "Фильтр отключает составные изображения карт"sv, // ru
        "Filter deaktiviert zusammengesetzte Kartenbilder"sv, // de
        "O filtro desativa imagens compostas"sv, // pt
        "Il filtro disattiva le immagini composite"sv, // it
        "Filter schakelt samengestelde kaartbeelden uit"sv, // nl
        "Filter slår av sammensatte kartbilder"sv, // nb
        "Filter stänger av sammansatta kartbilder"sv, // sv
        "Suodatus poistaa yhdistelmäkuvat käytöstä"sv, // fi
        "フィルター使用中は合成海図画像が無効です"sv, // ja
        "필터 사용 시 합성 해도 이미지 비활성화"sv, // ko
        "Filtr wyłącza złożone obrazy map"sv, // pl
        "Фільтр вимикає складені зображення карт"sv, // uk
        "Filtre birleşik harita görüntülerini kapatır"sv, // tr
        "توقف التصفية صور الخرائط المركبة"sv, // ar
        "Το φίλτρο απενεργοποιεί τις σύνθετες εικόνες"sv, // el
        "筛选时禁用合成海图图像"sv, // zh
        "فیلتر تصاویر ترکیبی نقشه را غیرفعال می‌کند"sv, // fa
        "Филтер искључује сложене слике карата"sv, // sr
        "Filtr vypne složené mapové obrazy"sv, // cs
        "Filtrul dezactivează imaginile compuse"sv, // ro
        "A szűrés letiltja az összetett térképképeket"sv, // hu
    },
    {
        "Follow vessel"sv, // en
        "Seguir barco"sv, // es
        "Suivre le bateau"sv, // fr
        "Следовать за судном"sv, // ru
        "Schiff folgen"sv, // de
        "Seguir embarcação"sv, // pt
        "Segui imbarcazione"sv, // it
        "Schip volgen"sv, // nl
        "Følg fartøy"sv, // nb
        "Följ fartyg"sv, // sv
        "Seuraa alusta"sv, // fi
        "自船追従"sv, // ja
        "선박 추적"sv, // ko
        "Śledź statek"sv, // pl
        "Стежити за судном"sv, // uk
        "Gemiyi izle"sv, // tr
        "تتبع السفينة"sv, // ar
        "Ακολούθηση σκάφους"sv, // el
        "跟随本船"sv, // zh
        "دنبال کردن شناور"sv, // fa
        "Прати пловило"sv, // sr
        "Sledovat plavidlo"sv, // cs
        "Urmărește nava"sv, // ro
        "Hajó követése"sv, // hu
    },
    {
        "Full"sv, // en
        "Completo"sv, // es
        "Complet"sv, // fr
        "Полная"sv, // ru
        "Vollständig"sv, // de
        "Completo"sv, // pt
        "Completo"sv, // it
        "Volledig"sv, // nl
        "Full"sv, // nb
        "Fullständig"sv, // sv
        "Täysi"sv, // fi
        "すべて"sv, // ja
        "전체"sv, // ko
        "Pełna"sv, // pl
        "Повна"sv, // uk
        "Tam"sv, // tr
        "كاملة"sv, // ar
        "Πλήρης"sv, // el
        "完整"sv, // zh
        "کامل"sv, // fa
        "Пуна"sv, // sr
        "Úplná"sv, // cs
        "Complet"sv, // ro
        "Teljes"sv, // hu
    },
    {
        "Full (inspection)"sv, // en
        "Completa (inspección)"sv, // es
        "Complet (inspection)"sv, // fr
        "Полный (осмотр)"sv, // ru
        "Vollständig (Prüfung)"sv, // de
        "Completo (inspeção)"sv, // pt
        "Completo (ispezione)"sv, // it
        "Volledig (inspectie)"sv, // nl
        "Full (inspeksjon)"sv, // nb
        "Fullständig (granskning)"sv, // sv
        "Täysi (tarkastus)"sv, // fi
        "詳細（調査）"sv, // ja
        "전체 (조사)"sv, // ko
        "Pełny (kontrola)"sv, // pl
        "Повний (огляд)"sv, // uk
        "Tam (inceleme)"sv, // tr
        "كامل (فحص)"sv, // ar
        "Πλήρης (έλεγχος)"sv, // el
        "完整（检查）"sv, // zh
        "کامل (بررسی)"sv, // fa
        "Пун (преглед)"sv, // sr
        "Úplný (kontrola)"sv, // cs
        "Complet (inspecție)"sv, // ro
        "Teljes (vizsgálat)"sv, // hu
    },
    {
        "Full screen"sv, // en
        "Pantalla completa"sv, // es
        "Plein écran"sv, // fr
        "Полный экран"sv, // ru
        "Vollbild"sv, // de
        "Tela cheia"sv, // pt
        "Schermo intero"sv, // it
        "Volledig scherm"sv, // nl
        "Fullskjerm"sv, // nb
        "Helskärm"sv, // sv
        "Koko näyttö"sv, // fi
        "全画面"sv, // ja
        "전체 화면"sv, // ko
        "Pełny ekran"sv, // pl
        "Повний екран"sv, // uk
        "Tam ekran"sv, // tr
        "ملء الشاشة"sv, // ar
        "Πλήρης οθόνη"sv, // el
        "全屏"sv, // zh
        "تمام‌صفحه"sv, // fa
        "Цео екран"sv, // sr
        "Celá obrazovka"sv, // cs
        "Ecran complet"sv, // ro
        "Teljes képernyő"sv, // hu
    },
    {
        "GPS status"sv, // en
        "Estado GPS"sv, // es
        "État GPS"sv, // fr
        "Состояние GPS"sv, // ru
        "GPS-Status"sv, // de
        "Estado GPS"sv, // pt
        "Stato GPS"sv, // it
        "GPS-status"sv, // nl
        "GPS-status"sv, // nb
        "GPS-status"sv, // sv
        "GPS-tila"sv, // fi
        "GPS状態"sv, // ja
        "GPS 상태"sv, // ko
        "Stan GPS"sv, // pl
        "Стан GPS"sv, // uk
        "GPS durumu"sv, // tr
        "حالة GPS"sv, // ar
        "Κατάσταση GPS"sv, // el
        "GPS 状态"sv, // zh
        "وضعیت GPS"sv, // fa
        "Стање GPS"sv, // sr
        "Stav GPS"sv, // cs
        "Stare GPS"sv, // ro
        "GPS-állapot"sv, // hu
    },
    {
        "Geographic information"sv, // en
        "Información geográfica"sv, // es
        "Informations géographiques"sv, // fr
        "Географические сведения"sv, // ru
        "Geoinformationen"sv, // de
        "Informações geográficas"sv, // pt
        "Informazioni geografiche"sv, // it
        "Geografische informatie"sv, // nl
        "Geografisk informasjon"sv, // nb
        "Geografisk information"sv, // sv
        "Paikkatiedot"sv, // fi
        "地理情報"sv, // ja
        "지리 정보"sv, // ko
        "Informacje geograficzne"sv, // pl
        "Географічні дані"sv, // uk
        "Coğrafi bilgiler"sv, // tr
        "معلومات جغرافية"sv, // ar
        "Γεωγραφικές πληροφορίες"sv, // el
        "地理信息"sv, // zh
        "اطلاعات جغرافیایی"sv, // fa
        "Географски подаци"sv, // sr
        "Zeměpisné informace"sv, // cs
        "Informații geografice"sv, // ro
        "Földrajzi adatok"sv, // hu
    },
    {
        "Geographic labels"sv, // en
        "Nombres geográficos"sv, // es
        "Noms géographiques"sv, // fr
        "Географические названия"sv, // ru
        "Ortsnamen"sv, // de
        "Nomes geográficos"sv, // pt
        "Nomi geografici"sv, // it
        "Plaatsnamen"sv, // nl
        "Stedsnavn"sv, // nb
        "Ortnamn"sv, // sv
        "Paikannimet"sv, // fi
        "地名"sv, // ja
        "지명"sv, // ko
        "Nazwy geograficzne"sv, // pl
        "Географічні назви"sv, // uk
        "Yer adları"sv, // tr
        "الأسماء الجغرافية"sv, // ar
        "Τοπωνύμια"sv, // el
        "地名"sv, // zh
        "نام‌های جغرافیایی"sv, // fa
        "Географски називи"sv, // sr
        "Místní názvy"sv, // cs
        "Nume geografice"sv, // ro
        "Földrajzi nevek"sv, // hu
    },
    {
        "German inland (ELWIS)"sv, // en
        "Interior Alemania (ELWIS)"sv, // es
        "Fluvial Allemagne (ELWIS)"sv, // fr
        "Реки Германии (ELWIS)"sv, // ru
        "Deutschland Binnen (ELWIS)"sv, // de
        "Interior Alemanha (ELWIS)"sv, // pt
        "Acque interne tedesche (ELWIS)"sv, // it
        "Binnenwater Duitsland (ELWIS)"sv, // nl
        "Tyskland innland (ELWIS)"sv, // nb
        "Tyskland inland (ELWIS)"sv, // sv
        "Saksan sisävedet (ELWIS)"sv, // fi
        "ドイツ内水面 (ELWIS)"sv, // ja
        "독일 내륙 (ELWIS)"sv, // ko
        "Śródlądowe Niemcy (ELWIS)"sv, // pl
        "Річки Німеччини (ELWIS)"sv, // uk
        "Almanya iç suları (ELWIS)"sv, // tr
        "مياه ألمانيا الداخلية (ELWIS)"sv, // ar
        "Ποτάμια Γερμανίας (ELWIS)"sv, // el
        "德国内河 (ELWIS)"sv, // zh
        "آب‌های داخلی آلمان (ELWIS)"sv, // fa
        "Реке Немачке (ELWIS)"sv, // sr
        "Řeky Německa (ELWIS)"sv, // cs
        "Ape interne Germania (ELWIS)"sv, // ro
        "Német belvizek (ELWIS)"sv, // hu
    },
    {
        "Heading line"sv, // en
        "Línea de rumbo"sv, // es
        "Ligne de cap"sv, // fr
        "Линия курса"sv, // ru
        "Kurslinie"sv, // de
        "Linha de rumo"sv, // pt
        "Linea di prua"sv, // it
        "Koerslijn"sv, // nl
        "Kurslinje"sv, // nb
        "Kurslinje"sv, // sv
        "Keulaviiva"sv, // fi
        "船首線"sv, // ja
        "선수선"sv, // ko
        "Linia kursu"sv, // pl
        "Лінія курсу"sv, // uk
        "Pruva çizgisi"sv, // tr
        "خط الاتجاه"sv, // ar
        "Γραμμή πλώρης"sv, // el
        "船首线"sv, // zh
        "خط جهت"sv, // fa
        "Линија курса"sv, // sr
        "Čára kurzu"sv, // cs
        "Linie de cap"sv, // ro
        "Orrvonal"sv, // hu
    },
    {
        "Hidden"sv, // en
        "Oculta"sv, // es
        "Masqué"sv, // fr
        "Скрыт"sv, // ru
        "Versteckt"sv, // de
        "Oculta"sv, // pt
        "Nascosto"sv, // it
        "Verborgen"sv, // nl
        "Skjult"sv, // nb
        "Dolt"sv, // sv
        "Piilossa"sv, // fi
        "非表示"sv, // ja
        "숨김"sv, // ko
        "Ukryta"sv, // pl
        "Сховано"sv, // uk
        "Gizli"sv, // tr
        "مخفية"sv, // ar
        "Κρυφό"sv, // el
        "隐藏"sv, // zh
        "پنهان"sv, // fa
        "Скривен"sv, // sr
        "Skrytá"sv, // cs
        "Ascuns"sv, // ro
        "Rejtett"sv, // hu
    },
    {
        "Hidden charts"sv, // en
        "Cartas ocultas"sv, // es
        "Cartes masquées"sv, // fr
        "Скрытые карты"sv, // ru
        "Verborgene Karten"sv, // de
        "Cartas ocultas"sv, // pt
        "Carte nascoste"sv, // it
        "Verborgen kaarten"sv, // nl
        "Skjulte kart"sv, // nb
        "Dolda sjökort"sv, // sv
        "Piilotetut kartat"sv, // fi
        "非表示の海図"sv, // ja
        "숨긴 해도"sv, // ko
        "Ukryte mapy"sv, // pl
        "Приховані карти"sv, // uk
        "Gizli haritalar"sv, // tr
        "الخرائط المخفية"sv, // ar
        "Κρυφοί χάρτες"sv, // el
        "已隐藏海图"sv, // zh
        "نقشه‌های پنهان"sv, // fa
        "Скривене карте"sv, // sr
        "Skryté mapy"sv, // cs
        "Hărți ascunse"sv, // ro
        "Rejtett térképek"sv, // hu
    },
    {
        "Hide"sv, // en
        "Ocultar"sv, // es
        "Masquer"sv, // fr
        "Скрыть"sv, // ru
        "Verbergen"sv, // de
        "Ocultar"sv, // pt
        "Nascondi"sv, // it
        "Verbergen"sv, // nl
        "Skjul"sv, // nb
        "Dölj"sv, // sv
        "Piilota"sv, // fi
        "隠す"sv, // ja
        "숨기기"sv, // ko
        "Ukryj"sv, // pl
        "Сховати"sv, // uk
        "Gizle"sv, // tr
        "إخفاء"sv, // ar
        "Απόκρυψη"sv, // el
        "隐藏"sv, // zh
        "پنهان"sv, // fa
        "Сакриј"sv, // sr
        "Skrýt"sv, // cs
        "Ascunde"sv, // ro
        "Elrejt"sv, // hu
    },
    {
        "High"sv, // en
        "Pleamar"sv, // es
        "Pleine mer"sv, // fr
        "Полная вода"sv, // ru
        "Hochwasser"sv, // de
        "Preamar"sv, // pt
        "Alta"sv, // it
        "Hoog"sv, // nl
        "Flo"sv, // nb
        "Högvatten"sv, // sv
        "Ylävesi"sv, // fi
        "満潮"sv, // ja
        "만조"sv, // ko
        "Przypływ"sv, // pl
        "Повна вода"sv, // uk
        "Yüksek"sv, // tr
        "المد"sv, // ar
        "Πλήμμη"sv, // el
        "高潮"sv, // zh
        "مد"sv, // fa
        "Плима"sv, // sr
        "Příliv"sv, // cs
        "Flux"sv, // ro
        "Dagály"sv, // hu
    },
    {
        "Hold for options"sv, // en
        "Mantenga pulsado para ver opciones"sv, // es
        "Appui long pour les options"sv, // fr
        "Удерживайте для настроек"sv, // ru
        "Halten für Optionen"sv, // de
        "Mantenha pressionado para opções"sv, // pt
        "Tenere premuto per le opzioni"sv, // it
        "Ingedrukt houden voor opties"sv, // nl
        "Hold for valg"sv, // nb
        "Håll för alternativ"sv, // sv
        "Valinnat pitkällä painalluksella"sv, // fi
        "長押しでオプションを表示"sv, // ja
        "길게 눌러 옵션 표시"sv, // ko
        "Przytrzymaj, aby zobaczyć opcje"sv, // pl
        "Утримуйте для параметрів"sv, // uk
        "Seçenekler için basılı tutun"sv, // tr
        "اضغط مطولاً للخيارات"sv, // ar
        "Πατήστε παρατεταμένα για επιλογές"sv, // el
        "长按查看选项"sv, // zh
        "برای گزینه‌ها نگه دارید"sv, // fa
        "Задржите за опције"sv, // sr
        "Pro možnosti podržte"sv, // cs
        "Țineți apăsat pentru opțiuni"sv, // ro
        "Tartsa nyomva a beállításokhoz"sv, // hu
    },
    {
        "Hold or right-click for options"sv, // en
        "Mantenga pulsado o haga clic derecho para ver opciones"sv, // es
        "Appui long ou clic droit pour les options"sv, // fr
        "Удерживайте или нажмите правой кнопкой для настроек"sv, // ru
        "Halten oder Rechtsklick für Optionen"sv, // de
        "Mantenha pressionado ou clique com o botão direito"sv, // pt
        "Tenere premuto o fare clic destro per le opzioni"sv, // it
        "Ingedrukt houden of rechtsklikken voor opties"sv, // nl
        "Hold eller høyreklikk for valg"sv, // nb
        "Håll eller högerklicka för alternativ"sv, // sv
        "Valinnat pitkällä tai oikealla painalluksella"sv, // fi
        "長押しまたは右クリックでオプションを表示"sv, // ja
        "길게 누르거나 우클릭하여 옵션 표시"sv, // ko
        "Przytrzymaj lub kliknij prawym przyciskiem po opcje"sv, // pl
        "Утримуйте або клацніть правою кнопкою для параметрів"sv, // uk
        "Seçenekler için basılı tutun veya sağ tıklayın"sv, // tr
        "اضغط مطولاً أو انقر بالزر الأيمن للخيارات"sv, // ar
        "Πατήστε παρατεταμένα ή κάντε δεξί κλικ για επιλογές"sv, // el
        "长按或右键查看选项"sv, // zh
        "برای گزینه‌ها نگه دارید یا راست کلیک کنید"sv, // fa
        "Задржите или кликните десним тастером за опције"sv, // sr
        "Pro možnosti podržte nebo klikněte pravým tlačítkem"sv, // cs
        "Țineți apăsat sau clic dreapta pentru opțiuni"sv, // ro
        "Tartsa nyomva vagy kattintson jobb gombbal a beállításokhoz"sv, // hu
    },
    {
        "In view"sv, // en
        "En vista"sv, // es
        "Affiché"sv, // fr
        "На экране"sv, // ru
        "Im Bild"sv, // de
        "Em vista"sv, // pt
        "In vista"sv, // it
        "In beeld"sv, // nl
        "I bildet"sv, // nb
        "I bild"sv, // sv
        "Näkyvissä"sv, // fi
        "表示中"sv, // ja
        "화면 내"sv, // ko
        "W widoku"sv, // pl
        "На екрані"sv, // uk
        "Ekranda"sv, // tr
        "معروض"sv, // ar
        "Σε προβολή"sv, // el
        "视图中"sv, // zh
        "در دید"sv, // fa
        "На екрану"sv, // sr
        "V záběru"sv, // cs
        "În vedere"sv, // ro
        "Látható"sv, // hu
    },
    {
        "Initial"sv, // en
        "Inicial"sv, // es
        "Initial"sv, // fr
        "Начальный"sv, // ru
        "Anfang"sv, // de
        "Inicial"sv, // pt
        "Iniziale"sv, // it
        "Begin"sv, // nl
        "Start"sv, // nb
        "Start"sv, // sv
        "Alku"sv, // fi
        "出発方位"sv, // ja
        "출발"sv, // ko
        "Początkowy"sv, // pl
        "Початковий"sv, // uk
        "Başlangıç"sv, // tr
        "البداية"sv, // ar
        "Αρχική"sv, // el
        "起始方位"sv, // zh
        "آغازین"sv, // fa
        "Почетни"sv, // sr
        "Počáteční"sv, // cs
        "Inițial"sv, // ro
        "Kezdő"sv, // hu
    },
    {
        "Inland water"sv, // en
        "Aguas interiores"sv, // es
        "Eaux intérieures"sv, // fr
        "Внутренние воды"sv, // ru
        "Binnengewässer"sv, // de
        "Águas interiores"sv, // pt
        "Acque interne"sv, // it
        "Binnenwater"sv, // nl
        "Innlandsvann"sv, // nb
        "Inlandsvatten"sv, // sv
        "Sisävedet"sv, // fi
        "内陸水域"sv, // ja
        "내륙 수역"sv, // ko
        "Wody śródlądowe"sv, // pl
        "Внутрішні води"sv, // uk
        "İç sular"sv, // tr
        "المياه الداخلية"sv, // ar
        "Εσωτερικά ύδατα"sv, // el
        "内陆水域"sv, // zh
        "آب‌های داخلی"sv, // fa
        "Унутрашње воде"sv, // sr
        "Vnitrozemské vody"sv, // cs
        "Ape interioare"sv, // ro
        "Belvizek"sv, // hu
    },
    {
        "Inspect"sv, // en
        "Examinar"sv, // es
        "Examiner"sv, // fr
        "Осмотр"sv, // ru
        "Prüfen"sv, // de
        "Inspecionar"sv, // pt
        "Ispeziona"sv, // it
        "Inspectie"sv, // nl
        "Undersøk"sv, // nb
        "Granska"sv, // sv
        "Tutki"sv, // fi
        "調べる"sv, // ja
        "조사"sv, // ko
        "Zbadaj"sv, // pl
        "Огляд"sv, // uk
        "İncele"sv, // tr
        "فحص"sv, // ar
        "Έλεγχος"sv, // el
        "查看"sv, // zh
        "بررسی"sv, // fa
        "Преглед"sv, // sr
        "Prověřit"sv, // cs
        "Verifică"sv, // ro
        "Vizsgálat"sv, // hu
    },
    {
        "Inspecting…"sv, // en
        "Examinando…"sv, // es
        "Examen…"sv, // fr
        "Осмотр…"sv, // ru
        "Prüfung…"sv, // de
        "Inspecionando…"sv, // pt
        "Ispezione…"sv, // it
        "Inspectie…"sv, // nl
        "Undersøker…"sv, // nb
        "Granskar…"sv, // sv
        "Tutkitaan…"sv, // fi
        "調査中…"sv, // ja
        "조사 중…"sv, // ko
        "Badanie…"sv, // pl
        "Огляд…"sv, // uk
        "İnceleniyor…"sv, // tr
        "جار الفحص…"sv, // ar
        "Έλεγχος…"sv, // el
        "检查中…"sv, // zh
        "در حال بررسی…"sv, // fa
        "Преглед…"sv, // sr
        "Kontrola…"sv, // cs
        "Verificare…"sv, // ro
        "Vizsgálat…"sv, // hu
    },
    {
        "Land exaggeration"sv, // en
        "Exageración terrestre"sv, // es
        "Exagération terrestre"sv, // fr
        "Усиление высот"sv, // ru
        "Landüberhöhung"sv, // de
        "Exagero terrestre"sv, // pt
        "Esagerazione terrestre"sv, // it
        "Landvergroting"sv, // nl
        "Høydeforsterkning"sv, // nb
        "Höjdförstärkning"sv, // sv
        "Korkeuskerroin"sv, // fi
        "陸地強調"sv, // ja
        "육지 과장"sv, // ko
        "Skala wysokości"sv, // pl
        "Посилення висот"sv, // uk
        "Kara abartısı"sv, // tr
        "تضخيم الارتفاع"sv, // ar
        "Ενίσχυση ύψους"sv, // el
        "陆地夸张系数"sv, // zh
        "بزرگنمایی ارتفاع"sv, // fa
        "Појачање висине"sv, // sr
        "Zvýraznění výšky"sv, // cs
        "Exagerare uscat"sv, // ro
        "Magassági szorzó"sv, // hu
    },
    {
        "Land relief"sv, // en
        "Relieve terrestre"sv, // es
        "Relief terrestre"sv, // fr
        "Рельеф суши"sv, // ru
        "Landrelief"sv, // de
        "Relevo terrestre"sv, // pt
        "Rilievo terrestre"sv, // it
        "Landreliëf"sv, // nl
        "Landrelieff"sv, // nb
        "Landrelief"sv, // sv
        "Maanpinta"sv, // fi
        "陸地地形"sv, // ja
        "육지 지형"sv, // ko
        "Rzeźba lądu"sv, // pl
        "Рельєф суші"sv, // uk
        "Kara yüzeyi"sv, // tr
        "تضاريس اليابسة"sv, // ar
        "Ανάγλυφο ξηράς"sv, // el
        "陆地地形"sv, // zh
        "ناهمواری خشکی"sv, // fa
        "Рељеф копна"sv, // sr
        "Reliéf pevniny"sv, // cs
        "Relief terestru"sv, // ro
        "Szárazföld"sv, // hu
    },
    {
        "Last GPS position"sv, // en
        "Última posición GPS"sv, // es
        "Dernière position GPS"sv, // fr
        "Последняя позиция GPS"sv, // ru
        "Letzte GPS-Position"sv, // de
        "Última posição GPS"sv, // pt
        "Ultima posizione GPS"sv, // it
        "Laatste GPS-positie"sv, // nl
        "Siste GPS-posisjon"sv, // nb
        "Senaste GPS-position"sv, // sv
        "Viimeisin GPS-sijainti"sv, // fi
        "最後のGPS位置"sv, // ja
        "마지막 GPS 위치"sv, // ko
        "Ostatnia pozycja GPS"sv, // pl
        "Остання позиція GPS"sv, // uk
        "Son GPS konumu"sv, // tr
        "آخر موقع GPS"sv, // ar
        "Τελευταία θέση GPS"sv, // el
        "最后的 GPS 位置"sv, // zh
        "آخرین موقعیت GPS"sv, // fa
        "Последња GPS позиција"sv, // sr
        "Poslední poloha GPS"sv, // cs
        "Ultima poziție GPS"sv, // ro
        "Utolsó GPS-pozíció"sv, // hu
    },
    {
        "Layers"sv, // en
        "Capas"sv, // es
        "Calques"sv, // fr
        "Слои"sv, // ru
        "Ebenen"sv, // de
        "Camadas"sv, // pt
        "Livelli"sv, // it
        "Lagen"sv, // nl
        "Lag"sv, // nb
        "Lager"sv, // sv
        "Tasot"sv, // fi
        "レイヤー"sv, // ja
        "레이어"sv, // ko
        "Warstwy"sv, // pl
        "Шари"sv, // uk
        "Katmanlar"sv, // tr
        "الطبقات"sv, // ar
        "Επίπεδα"sv, // el
        "图层"sv, // zh
        "لایه‌ها"sv, // fa
        "Слојеви"sv, // sr
        "Vrstvy"sv, // cs
        "Straturi"sv, // ro
        "Rétegek"sv, // hu
    },
    {
        "Layers hidden"sv, // en
        "Capas ocultas"sv, // es
        "Calques masqués"sv, // fr
        "Слои скрыты"sv, // ru
        "Ebenen verborgen"sv, // de
        "Camadas ocultas"sv, // pt
        "Livelli nascosti"sv, // it
        "Lagen verborgen"sv, // nl
        "Skjulte lag"sv, // nb
        "Dolda lager"sv, // sv
        "Tasoja piilossa"sv, // fi
        "非表示のレイヤーあり"sv, // ja
        "숨긴 레이어 있음"sv, // ko
        "Ukryte warstwy"sv, // pl
        "Приховані шари"sv, // uk
        "Gizli katmanlar"sv, // tr
        "طبقات مخفية"sv, // ar
        "Κρυφά επίπεδα"sv, // el
        "有隐藏图层"sv, // zh
        "لایه‌های پنهان"sv, // fa
        "Скривени слојеви"sv, // sr
        "Skryté vrstvy"sv, // cs
        "Straturi ascunse"sv, // ro
        "Rejtett rétegek"sv, // hu
    },
    {
        "Light azimuth"sv, // en
        "Acimut de luz"sv, // es
        "Azimut lumineux"sv, // fr
        "Азимут света"sv, // ru
        "Lichtazimut"sv, // de
        "Azimute da luz"sv, // pt
        "Azimut luce"sv, // it
        "Lichtazimut"sv, // nl
        "Lysretning"sv, // nb
        "Ljusriktning"sv, // sv
        "Valon suunta"sv, // fi
        "光源方位"sv, // ja
        "광원 방위각"sv, // ko
        "Azymut światła"sv, // pl
        "Азимут світла"sv, // uk
        "Işık azimutu"sv, // tr
        "سمت الضوء"sv, // ar
        "Αζιμούθιο φωτός"sv, // el
        "光源方位角"sv, // zh
        "سمت نور"sv, // fa
        "Азимут светла"sv, // sr
        "Azimut světla"sv, // cs
        "Azimut lumină"sv, // ro
        "Fény iránya"sv, // hu
    },
    {
        "Light elevation"sv, // en
        "Elevación de luz"sv, // es
        "Hauteur de lumière"sv, // fr
        "Угол света"sv, // ru
        "Lichthöhe"sv, // de
        "Elevação da luz"sv, // pt
        "Elevazione luce"sv, // it
        "Lichthoogte"sv, // nl
        "Lyshøyde"sv, // nb
        "Ljushöjd"sv, // sv
        "Valon korkeus"sv, // fi
        "光源高度"sv, // ja
        "광원 고도"sv, // ko
        "Wysokość światła"sv, // pl
        "Висота світла"sv, // uk
        "Işık yüksekliği"sv, // tr
        "ارتفاع الضوء"sv, // ar
        "Ύψος φωτός"sv, // el
        "光源高度角"sv, // zh
        "ارتفاع نور"sv, // fa
        "Висина светла"sv, // sr
        "Výška světla"sv, // cs
        "Elevație lumină"sv, // ro
        "Fény magassága"sv, // hu
    },
    {
        "Loading"sv, // en
        "Cargando"sv, // es
        "Chargement"sv, // fr
        "Загрузка"sv, // ru
        "Laden"sv, // de
        "Carregando"sv, // pt
        "Caricamento"sv, // it
        "Laden"sv, // nl
        "Laster"sv, // nb
        "Läser in"sv, // sv
        "Ladataan"sv, // fi
        "読込中"sv, // ja
        "로딩 중"sv, // ko
        "Ładowanie"sv, // pl
        "Завантаження"sv, // uk
        "Yükleniyor"sv, // tr
        "تحميل"sv, // ar
        "Φόρτωση"sv, // el
        "加载中"sv, // zh
        "بارگذاری"sv, // fa
        "Учитавање"sv, // sr
        "Načítání"sv, // cs
        "Încărcare"sv, // ro
        "Betöltés"sv, // hu
    },
    {
        "Loading NOAA portrayal"sv, // en
        "Cargando vista NOAA"sv, // es
        "Chargement du rendu NOAA"sv, // fr
        "Загрузка изображения NOAA"sv, // ru
        "NOAA-Darstellung laden"sv, // de
        "Carregando vista NOAA"sv, // pt
        "Caricamento vista NOAA"sv, // it
        "NOAA-weergave laden"sv, // nl
        "Laster NOAA-visning"sv, // nb
        "Läser in NOAA-vy"sv, // sv
        "Ladataan NOAA-näkymää"sv, // fi
        "NOAA表示読込中"sv, // ja
        "NOAA 표시 로드 중"sv, // ko
        "Ładowanie widoku NOAA"sv, // pl
        "Завантаження вигляду NOAA"sv, // uk
        "NOAA görünümü yükleniyor"sv, // tr
        "تحميل عرض NOAA"sv, // ar
        "Φόρτωση προβολής NOAA"sv, // el
        "正在加载 NOAA 图像"sv, // zh
        "بارگذاری نمای NOAA"sv, // fa
        "Учитавање приказа NOAA"sv, // sr
        "Načítání zobrazení NOAA"sv, // cs
        "Încărcare vedere NOAA"sv, // ro
        "NOAA nézet betöltése"sv, // hu
    },
    {
        "Loading charts"sv, // en
        "Cargando cartas"sv, // es
        "Chargement des cartes"sv, // fr
        "Загрузка карт"sv, // ru
        "Karten laden"sv, // de
        "Carregando cartas"sv, // pt
        "Caricamento carte"sv, // it
        "Kaarten laden"sv, // nl
        "Laster kart"sv, // nb
        "Läser in sjökort"sv, // sv
        "Ladataan karttoja"sv, // fi
        "海図読込中"sv, // ja
        "해도 로딩 중"sv, // ko
        "Ładowanie map"sv, // pl
        "Завантаження карт"sv, // uk
        "Haritalar yükleniyor"sv, // tr
        "تحميل الخرائط"sv, // ar
        "Φόρτωση χαρτών"sv, // el
        "正在加载海图"sv, // zh
        "بارگذاری نقشه‌ها"sv, // fa
        "Учитавање карата"sv, // sr
        "Načítání map"sv, // cs
        "Încărcare hărți"sv, // ro
        "Térképek betöltése"sv, // hu
    },
    {
        "Loading relief detail"sv, // en
        "Cargando relieve"sv, // es
        "Chargement du relief"sv, // fr
        "Загрузка рельефа"sv, // ru
        "Relief laden"sv, // de
        "Carregando relevo"sv, // pt
        "Caricamento rilievo"sv, // it
        "Reliëf laden"sv, // nl
        "Laster relieff"sv, // nb
        "Läser in relief"sv, // sv
        "Ladataan maastoa"sv, // fi
        "地形読込中"sv, // ja
        "지형 로드 중"sv, // ko
        "Ładowanie rzeźby"sv, // pl
        "Завантаження рельєфу"sv, // uk
        "Arazi yükleniyor"sv, // tr
        "تحميل التضاريس"sv, // ar
        "Φόρτωση ανάγλυφου"sv, // el
        "正在加载地形"sv, // zh
        "بارگذاری ناهمواری"sv, // fa
        "Учитавање рељефа"sv, // sr
        "Načítání reliéfu"sv, // cs
        "Încărcare relief"sv, // ro
        "Domborzat betöltése"sv, // hu
    },
    {
        "Local ENC files"sv, // en
        "Archivos ENC locales"sv, // es
        "Fichiers ENC locaux"sv, // fr
        "Локальные ENC"sv, // ru
        "Lokale ENC-Dateien"sv, // de
        "Arquivos ENC locais"sv, // pt
        "File ENC locali"sv, // it
        "Lokale ENC-bestanden"sv, // nl
        "Lokale ENC-filer"sv, // nb
        "Lokala ENC-filer"sv, // sv
        "Paikalliset ENC-tiedostot"sv, // fi
        "ローカルENC"sv, // ja
        "로컬 ENC 파일"sv, // ko
        "Lokalne pliki ENC"sv, // pl
        "Локальні ENC"sv, // uk
        "Yerel ENC dosyaları"sv, // tr
        "ملفات ENC محلية"sv, // ar
        "Τοπικά αρχεία ENC"sv, // el
        "本地 ENC 文件"sv, // zh
        "پرونده‌های محلی ENC"sv, // fa
        "Локални ENC"sv, // sr
        "Místní soubory ENC"sv, // cs
        "Fișiere ENC locale"sv, // ro
        "Helyi ENC fájlok"sv, // hu
    },
    {
        "Look ahead"sv, // en
        "Anticipar"sv, // es
        "Anticipation"sv, // fr
        "Упреждение"sv, // ru
        "Vorausschau"sv, // de
        "Antecipar"sv, // pt
        "Anticipo"sv, // it
        "Vooruitkijken"sv, // nl
        "Se frem"sv, // nb
        "Se framåt"sv, // sv
        "Ennakointi"sv, // fi
        "前方を表示"sv, // ja
        "앞 보기"sv, // ko
        "Wyprzedzenie"sv, // pl
        "Випередження"sv, // uk
        "İleri bakış"sv, // tr
        "استباق"sv, // ar
        "Προβολή εμπρός"sv, // el
        "前瞻"sv, // zh
        "نگاه به جلو"sv, // fa
        "Поглед унапред"sv, // sr
        "Výhled vpřed"sv, // cs
        "Avans"sv, // ro
        "Előretekintés"sv, // hu
    },
    {
        "Low"sv, // en
        "Bajamar"sv, // es
        "Basse mer"sv, // fr
        "Малая вода"sv, // ru
        "Niedrigwasser"sv, // de
        "Baixa-mar"sv, // pt
        "Bassa"sv, // it
        "Laag"sv, // nl
        "Fjære"sv, // nb
        "Lågvatten"sv, // sv
        "Alavesi"sv, // fi
        "干潮"sv, // ja
        "간조"sv, // ko
        "Odpływ"sv, // pl
        "Мала вода"sv, // uk
        "Alçak"sv, // tr
        "الجزر"sv, // ar
        "Ρηχία"sv, // el
        "低潮"sv, // zh
        "جزر"sv, // fa
        "Осека"sv, // sr
        "Odliv"sv, // cs
        "Reflux"sv, // ro
        "Apály"sv, // hu
    },
    {
        "METERS"sv, // en
        "METROS"sv, // es
        "MÈTRES"sv, // fr
        "МЕТРЫ"sv, // ru
        "METER"sv, // de
        "METROS"sv, // pt
        "METRI"sv, // it
        "METER"sv, // nl
        "METER"sv, // nb
        "METER"sv, // sv
        "METRIT"sv, // fi
        "メートル"sv, // ja
        "미터"sv, // ko
        "METRY"sv, // pl
        "МЕТРИ"sv, // uk
        "METRE"sv, // tr
        "أمتار"sv, // ar
        "ΜΕΤΡΑ"sv, // el
        "米"sv, // zh
        "متر"sv, // fa
        "МЕТРИ"sv, // sr
        "METRY"sv, // cs
        "METRI"sv, // ro
        "MÉTER"sv, // hu
    },
    {
        "MIXED UNITS"sv, // en
        "UNID. MIXTAS"sv, // es
        "UNITÉS MIXTES"sv, // fr
        "РАЗНЫЕ ЕД."sv, // ru
        "GEMISCHT"sv, // de
        "UNID. MISTAS"sv, // pt
        "UNITÀ MISTE"sv, // it
        "GEMENGD"sv, // nl
        "BLANDET"sv, // nb
        "BLANDAT"sv, // sv
        "ERI YKSIKÖT"sv, // fi
        "単位混在"sv, // ja
        "단위 혼합"sv, // ko
        "RÓŻNE JEDN."sv, // pl
        "РІЗНІ ОД."sv, // uk
        "KARIŞIK"sv, // tr
        "وحدات مختلطة"sv, // ar
        "ΜΙΚΤΕΣ ΜΟΝ."sv, // el
        "混合单位"sv, // zh
        "واحدهای مختلف"sv, // fa
        "РАЗНЕ ЈЕД."sv, // sr
        "RŮZNÉ JEDN."sv, // cs
        "UNITĂȚI MIXTE"sv, // ro
        "VEGYES"sv, // hu
    },
    {
        "Magnification"sv, // en
        "Ampliación"sv, // es
        "Agrandissement"sv, // fr
        "Увеличение"sv, // ru
        "Vergrößerung"sv, // de
        "Ampliação"sv, // pt
        "Ingrandimento"sv, // it
        "Vergroting"sv, // nl
        "Forstørrelse"sv, // nb
        "Förstoring"sv, // sv
        "Suurennus"sv, // fi
        "拡大率"sv, // ja
        "확대"sv, // ko
        "Powiększenie"sv, // pl
        "Збільшення"sv, // uk
        "Büyütme"sv, // tr
        "التكبير"sv, // ar
        "Μεγέθυνση"sv, // el
        "放大"sv, // zh
        "بزرگ‌نمایی"sv, // fa
        "Увећање"sv, // sr
        "Zvětšení"sv, // cs
        "Mărire"sv, // ro
        "Nagyítás"sv, // hu
    },
    {
        "Man overboard"sv, // en
        "Hombre al agua"sv, // es
        "Homme à la mer"sv, // fr
        "Человек за бортом"sv, // ru
        "Mann über Bord"sv, // de
        "Homem ao mar"sv, // pt
        "Uomo in mare"sv, // it
        "Man overboord"sv, // nl
        "Mann over bord"sv, // nb
        "Man överbord"sv, // sv
        "Mies yli laidan"sv, // fi
        "落水者"sv, // ja
        "익수자"sv, // ko
        "Człowiek za burtą"sv, // pl
        "Людина за бортом"sv, // uk
        "Denize adam düştü"sv, // tr
        "رجل في البحر"sv, // ar
        "Άνθρωπος στη θάλασσα"sv, // el
        "人员落水"sv, // zh
        "سقوط به دریا"sv, // fa
        "Човек у мору"sv, // sr
        "Muž přes palubu"sv, // cs
        "Om la apă"sv, // ro
        "Ember a vízben"sv, // hu
    },
    {
        "Measure distance"sv, // en
        "Medir distancia"sv, // es
        "Mesurer la distance"sv, // fr
        "Измерить расстояние"sv, // ru
        "Distanz messen"sv, // de
        "Medir distância"sv, // pt
        "Misura distanza"sv, // it
        "Afstand meten"sv, // nl
        "Mål avstand"sv, // nb
        "Mät avstånd"sv, // sv
        "Mittaa etäisyys"sv, // fi
        "距離を測る"sv, // ja
        "거리 측정"sv, // ko
        "Zmierz odległość"sv, // pl
        "Виміряти відстань"sv, // uk
        "Mesafe ölç"sv, // tr
        "قياس المسافة"sv, // ar
        "Μέτρηση απόστασης"sv, // el
        "测量距离"sv, // zh
        "اندازه‌گیری فاصله"sv, // fa
        "Измери растојање"sv, // sr
        "Měřit vzdálenost"sv, // cs
        "Măsoară distanța"sv, // ro
        "Távolság mérése"sv, // hu
    },
    {
        "Memory limit"sv, // en
        "Límite de memoria"sv, // es
        "Limite mémoire"sv, // fr
        "Лимит памяти"sv, // ru
        "Speichergrenze"sv, // de
        "Limite de memória"sv, // pt
        "Limite memoria"sv, // it
        "Geheugenlimiet"sv, // nl
        "Minnegrense"sv, // nb
        "Minnesgräns"sv, // sv
        "Muistiraja"sv, // fi
        "メモリ制限"sv, // ja
        "메모리 한도"sv, // ko
        "Limit pamięci"sv, // pl
        "Ліміт пам’яті"sv, // uk
        "Bellek sınırı"sv, // tr
        "حد الذاكرة"sv, // ar
        "Όριο μνήμης"sv, // el
        "内存限制"sv, // zh
        "محدودیت حافظه"sv, // fa
        "Ограничење меморије"sv, // sr
        "Limit paměti"sv, // cs
        "Limită memorie"sv, // ro
        "Memóriakorlát"sv, // hu
    },
    {
        "Menu"sv, // en
        "Menú"sv, // es
        "Menu"sv, // fr
        "Меню"sv, // ru
        "Menü"sv, // de
        "Menu"sv, // pt
        "Menu"sv, // it
        "Menu"sv, // nl
        "Meny"sv, // nb
        "Meny"sv, // sv
        "Valikko"sv, // fi
        "メニュー"sv, // ja
        "메뉴"sv, // ko
        "Menu"sv, // pl
        "Меню"sv, // uk
        "Menü"sv, // tr
        "القائمة"sv, // ar
        "Μενού"sv, // el
        "菜单"sv, // zh
        "منو"sv, // fa
        "Мени"sv, // sr
        "Nabídka"sv, // cs
        "Meniu"sv, // ro
        "Menü"sv, // hu
    },
    {
        "More"sv, // en
        "Más"sv, // es
        "Suite"sv, // fr
        "Ещё"sv, // ru
        "Weiter"sv, // de
        "Mais"sv, // pt
        "Altro"sv, // it
        "Meer"sv, // nl
        "Mer"sv, // nb
        "Mer"sv, // sv
        "Lisää"sv, // fi
        "次へ"sv, // ja
        "더 보기"sv, // ko
        "Więcej"sv, // pl
        "Ще"sv, // uk
        "Devam"sv, // tr
        "المزيد"sv, // ar
        "Άλλα"sv, // el
        "更多"sv, // zh
        "بیشتر"sv, // fa
        "Још"sv, // sr
        "Další"sv, // cs
        "Mai mult"sv, // ro
        "Tovább"sv, // hu
    },
    {
        "Move mark"sv, // en
        "Mover marca"sv, // es
        "Déplacer"sv, // fr
        "Переместить"sv, // ru
        "Verschieben"sv, // de
        "Mover marca"sv, // pt
        "Sposta segno"sv, // it
        "Verplaatsen"sv, // nl
        "Flytt merket"sv, // nb
        "Flytta märket"sv, // sv
        "Siirrä merkki"sv, // fi
        "マーク移動"sv, // ja
        "표시 이동"sv, // ko
        "Przesuń znak"sv, // pl
        "Перемістити"sv, // uk
        "İşareti taşı"sv, // tr
        "نقل العلامة"sv, // ar
        "Μετακίνηση"sv, // el
        "移动标记"sv, // zh
        "جابه‌جایی نشانه"sv, // fa
        "Помери ознаку"sv, // sr
        "Přesunout"sv, // cs
        "Mută marcajul"sv, // ro
        "Áthelyezés"sv, // hu
    },
    {
        "NOAA online tiles"sv, // en
        "Teselas NOAA en línea"sv, // es
        "Tuiles NOAA en ligne"sv, // fr
        "Онлайн-тайлы NOAA"sv, // ru
        "NOAA-Onlinekacheln"sv, // de
        "Mosaicos NOAA online"sv, // pt
        "Tasselli NOAA online"sv, // it
        "Online NOAA-tegels"sv, // nl
        "NOAA-nettfliser"sv, // nb
        "NOAA-rutor online"sv, // sv
        "NOAA-verkkotiilet"sv, // fi
        "NOAAオンラインタイル"sv, // ja
        "NOAA 온라인 타일"sv, // ko
        "Kafelki NOAA online"sv, // pl
        "Онлайн-тайли NOAA"sv, // uk
        "NOAA çevrimiçi karolar"sv, // tr
        "بلاطات NOAA عبر الإنترنت"sv, // ar
        "Πλακίδια NOAA online"sv, // el
        "NOAA 在线瓦片"sv, // zh
        "کاشی‌های آنلاین NOAA"sv, // fa
        "NOAA плочице на мрежи"sv, // sr
        "Dlaždice NOAA online"sv, // cs
        "Dale NOAA online"sv, // ro
        "NOAA online csempék"sv, // hu
    },
    {
        "Nautical charts"sv, // en
        "Cartas náuticas"sv, // es
        "Cartes marines"sv, // fr
        "Морские карты"sv, // ru
        "Seekarten"sv, // de
        "Cartas náuticas"sv, // pt
        "Carte nautiche"sv, // it
        "Zeekaarten"sv, // nl
        "Sjøkart"sv, // nb
        "Sjökort"sv, // sv
        "Merikartat"sv, // fi
        "海図"sv, // ja
        "해도"sv, // ko
        "Mapy morskie"sv, // pl
        "Морські карти"sv, // uk
        "Deniz haritaları"sv, // tr
        "الخرائط البحرية"sv, // ar
        "Ναυτικοί χάρτες"sv, // el
        "海图"sv, // zh
        "نقشه‌های دریایی"sv, // fa
        "Поморске карте"sv, // sr
        "Námořní mapy"sv, // cs
        "Hărți nautice"sv, // ro
        "Tengeri térképek"sv, // hu
    },
    {
        "Nearest land"sv, // en
        "Tierra más cercana"sv, // es
        "Terre la plus proche"sv, // fr
        "Ближайшая суша"sv, // ru
        "Nächstes Land"sv, // de
        "Terra mais próxima"sv, // pt
        "Terra più vicina"sv, // it
        "Dichtstbijzijnde land"sv, // nl
        "Nærmeste land"sv, // nb
        "Närmaste land"sv, // sv
        "Lähin maa"sv, // fi
        "最寄りの陸地"sv, // ja
        "가장 가까운 육지"sv, // ko
        "Najbliższy ląd"sv, // pl
        "Найближча суша"sv, // uk
        "En yakın kara"sv, // tr
        "أقرب يابسة"sv, // ar
        "Πλησιέστερη ξηρά"sv, // el
        "最近陆地"sv, // zh
        "نزدیک‌ترین خشکی"sv, // fa
        "Најближе копно"sv, // sr
        "Nejbližší pevnina"sv, // cs
        "Cel mai apropiat uscat"sv, // ro
        "Legközelebbi part"sv, // hu
    },
    {
        "Next object"sv, // en
        "Otro objeto"sv, // es
        "Objet suivant"sv, // fr
        "След. объект"sv, // ru
        "Nächstes Objekt"sv, // de
        "Próximo objeto"sv, // pt
        "Altro oggetto"sv, // it
        "Volgend object"sv, // nl
        "Neste objekt"sv, // nb
        "Nästa objekt"sv, // sv
        "Seuraava kohde"sv, // fi
        "次の対象"sv, // ja
        "다음 객체"sv, // ko
        "Kolejny obiekt"sv, // pl
        "Наст. об’єкт"sv, // uk
        "Sonraki nesne"sv, // tr
        "العنصر التالي"sv, // ar
        "Επόμενο στοιχείο"sv, // el
        "下一对象"sv, // zh
        "شیء بعدی"sv, // fa
        "Следећи објекат"sv, // sr
        "Další objekt"sv, // cs
        "Obiect următor"sv, // ro
        "Következő elem"sv, // hu
    },
    {
        "Night"sv, // en
        "Noche"sv, // es
        "Nuit"sv, // fr
        "Ночь"sv, // ru
        "Nacht"sv, // de
        "Noite"sv, // pt
        "Notte"sv, // it
        "Nacht"sv, // nl
        "Natt"sv, // nb
        "Natt"sv, // sv
        "Yö"sv, // fi
        "夜"sv, // ja
        "야간"sv, // ko
        "Noc"sv, // pl
        "Ніч"sv, // uk
        "Gece"sv, // tr
        "ليل"sv, // ar
        "Νύχτα"sv, // el
        "夜间"sv, // zh
        "شب"sv, // fa
        "Ноћ"sv, // sr
        "Noc"sv, // cs
        "Noapte"sv, // ro
        "Éjszaka"sv, // hu
    },
    {
        "Night shadow"sv, // en
        "Sombra nocturna"sv, // es
        "Ombre de la nuit"sv, // fr
        "Ночная тень"sv, // ru
        "Nachtseite"sv, // de
        "Sombra da noite"sv, // pt
        "Ombra notturna"sv, // it
        "Nachtschaduw"sv, // nl
        "Nattskygge"sv, // nb
        "Nattskugga"sv, // sv
        "Yön varjo"sv, // fi
        "夜の影"sv, // ja
        "밤 그림자"sv, // ko
        "Cień nocy"sv, // pl
        "Нічна тінь"sv, // uk
        "Gece gölgesi"sv, // tr
        "ظل الليل"sv, // ar
        "Σκιά της νύχτας"sv, // el
        "夜间阴影"sv, // zh
        "سایهٔ شب"sv, // fa
        "Ноћна сенка"sv, // sr
        "Noční stín"sv, // cs
        "Umbra nopții"sv, // ro
        "Éjszakai árnyék"sv, // hu
    },
    {
        "No chart layers registered"sv, // en
        "No hay capas"sv, // es
        "Aucun calque"sv, // fr
        "Нет слоёв"sv, // ru
        "Keine Kartenebenen"sv, // de
        "Sem camadas"sv, // pt
        "Nessun livello"sv, // it
        "Geen kaartlagen"sv, // nl
        "Ingen kartlag"sv, // nb
        "Inga kartlager"sv, // sv
        "Ei karttatasoja"sv, // fi
        "レイヤーなし"sv, // ja
        "레이어 없음"sv, // ko
        "Brak warstw"sv, // pl
        "Немає шарів"sv, // uk
        "Katman yok"sv, // tr
        "لا توجد طبقات"sv, // ar
        "Χωρίς επίπεδα"sv, // el
        "无图层"sv, // zh
        "لایه‌ای نیست"sv, // fa
        "Нема слојева"sv, // sr
        "Žádné vrstvy"sv, // cs
        "Fără straturi"sv, // ro
        "Nincsenek rétegek"sv, // hu
    },
    {
        "No contour"sv, // en
        "Sin isóbata"sv, // es
        "Sans isobathe"sv, // fr
        "Нет изобаты"sv, // ru
        "Keine Kontur"sv, // de
        "Sem isóbata"sv, // pt
        "Nessuna isobata"sv, // it
        "Geen contour"sv, // nl
        "Ingen kontur"sv, // nb
        "Ingen kontur"sv, // sv
        "Ei käyrää"sv, // fi
        "等深線なし"sv, // ja
        "등심선 없음"sv, // ko
        "Brak izobaty"sv, // pl
        "Немає ізобати"sv, // uk
        "Kontur yok"sv, // tr
        "لا خط عمق"sv, // ar
        "Χωρίς ισοβαθή"sv, // el
        "无等深线"sv, // zh
        "بدون منحنی"sv, // fa
        "Нема изобате"sv, // sr
        "Bez izobaty"sv, // cs
        "Fără izobată"sv, // ro
        "Nincs mélységvonal"sv, // hu
    },
    {
        "No prepared stations in view"sv, // en
        "Sin estaciones preparadas a la vista"sv, // es
        "Aucune station prête en vue"sv, // fr
        "Нет готовых станций в поле зрения"sv, // ru
        "Keine vorbereiteten Stationen in Sicht"sv, // de
        "Sem estações preparadas à vista"sv, // pt
        "Nessuna stazione pronta in vista"sv, // it
        "Geen voorbereide stations in beeld"sv, // nl
        "Ingen klargjorte stasjoner i bildet"sv, // nb
        "Inga klara stationer i bild"sv, // sv
        "Ei valmiita asemia näkyvissä"sv, // fi
        "範囲内に準備済みの観測所なし"sv, // ja
        "화면에 준비된 관측소 없음"sv, // ko
        "Brak gotowych stacji w widoku"sv, // pl
        "Немає готових станцій у полі зору"sv, // uk
        "Görünümde hazır istasyon yok"sv, // tr
        "لا محطات جاهزة في العرض"sv, // ar
        "Δεν υπάρχουν έτοιμοι σταθμοί"sv, // el
        "视图中无已准备的站点"sv, // zh
        "ایستگاه آماده‌ای در دید نیست"sv, // fa
        "Нема спремних станица у приказу"sv, // sr
        "V záběru nejsou připravené stanice"sv, // cs
        "Nicio stație pregătită în vedere"sv, // ro
        "Nincs előkészített állomás a nézetben"sv, // hu
    },
    {
        "North up"sv, // en
        "Norte arriba"sv, // es
        "Nord en haut"sv, // fr
        "Север вверху"sv, // ru
        "Norden oben"sv, // de
        "Norte para cima"sv, // pt
        "Nord in alto"sv, // it
        "Noorden boven"sv, // nl
        "Nord opp"sv, // nb
        "Norr uppåt"sv, // sv
        "Pohjoinen ylös"sv, // fi
        "北を上"sv, // ja
        "북쪽 위로"sv, // ko
        "Północ u góry"sv, // pl
        "Північ угорі"sv, // uk
        "Kuzey yukarı"sv, // tr
        "الشمال للأعلى"sv, // ar
        "Βορράς επάνω"sv, // el
        "北向上"sv, // zh
        "شمال بالا"sv, // fa
        "Север горе"sv, // sr
        "Sever nahoře"sv, // cs
        "Nordul sus"sv, // ro
        "Észak felül"sv, // hu
    },
    {
        "Notice"sv, // en
        "Aviso"sv, // es
        "Avis"sv, // fr
        "Извещение"sv, // ru
        "Hinweis"sv, // de
        "Aviso"sv, // pt
        "Avviso"sv, // it
        "Bericht"sv, // nl
        "Melding"sv, // nb
        "Meddelande"sv, // sv
        "Tiedote"sv, // fi
        "通報"sv, // ja
        "공지"sv, // ko
        "Uwaga"sv, // pl
        "Повідомлення"sv, // uk
        "Bildirim"sv, // tr
        "إشعار"sv, // ar
        "Αγγελία"sv, // el
        "通知"sv, // zh
        "اطلاعیه"sv, // fa
        "Обавештење"sv, // sr
        "Oznámení"sv, // cs
        "Aviz"sv, // ro
        "Értesítés"sv, // hu
    },
    {
        "Off"sv, // en
        "Desactivado"sv, // es
        "Désactivé"sv, // fr
        "Выкл."sv, // ru
        "Aus"sv, // de
        "Desativado"sv, // pt
        "Disattivato"sv, // it
        "Uit"sv, // nl
        "Av"sv, // nb
        "Av"sv, // sv
        "Pois"sv, // fi
        "オフ"sv, // ja
        "꺼짐"sv, // ko
        "Wył."sv, // pl
        "Вимк."sv, // uk
        "Kapalı"sv, // tr
        "متوقف"sv, // ar
        "Ανενεργό"sv, // el
        "关闭"sv, // zh
        "خاموش"sv, // fa
        "Искљ."sv, // sr
        "Vypnuto"sv, // cs
        "Oprit"sv, // ro
        "Ki"sv, // hu
    },
    {
        "On"sv, // en
        "Activado"sv, // es
        "Activé"sv, // fr
        "Вкл."sv, // ru
        "Ein"sv, // de
        "Ativado"sv, // pt
        "Attivato"sv, // it
        "Aan"sv, // nl
        "På"sv, // nb
        "På"sv, // sv
        "Päällä"sv, // fi
        "オン"sv, // ja
        "켜짐"sv, // ko
        "Wł."sv, // pl
        "Увімк."sv, // uk
        "Açık"sv, // tr
        "مفعّل"sv, // ar
        "Ενεργό"sv, // el
        "开启"sv, // zh
        "روشن"sv, // fa
        "Укљ."sv, // sr
        "Zapnuto"sv, // cs
        "Pornit"sv, // ro
        "Be"sv, // hu
    },
    {
        "Only"sv, // en
        "Solo"sv, // es
        "Seule"sv, // fr
        "Только"sv, // ru
        "Einzeln"sv, // de
        "Só esta"sv, // pt
        "Solo"sv, // it
        "Alleen"sv, // nl
        "Kun"sv, // nb
        "Endast"sv, // sv
        "Vain"sv, // fi
        "単独"sv, // ja
        "단독"sv, // ko
        "Tylko"sv, // pl
        "Лише"sv, // uk
        "Yalnız"sv, // tr
        "فقط"sv, // ar
        "Μόνο"sv, // el
        "单张"sv, // zh
        "فقط"sv, // fa
        "Само"sv, // sr
        "Pouze"sv, // cs
        "Doar"sv, // ro
        "Csak"sv, // hu
    },
    {
        "Original sheet"sv, // en
        "Hoja original"sv, // es
        "Feuille originale"sv, // fr
        "Исходный лист"sv, // ru
        "Originalblatt"sv, // de
        "Folha original"sv, // pt
        "Foglio originale"sv, // it
        "Origineel blad"sv, // nl
        "Originalt kartblad"sv, // nb
        "Originalblad"sv, // sv
        "Alkuperäinen lehti"sv, // fi
        "元の図"sv, // ja
        "원본 도면"sv, // ko
        "Oryginalny arkusz"sv, // pl
        "Оригінальний аркуш"sv, // uk
        "Özgün pafta"sv, // tr
        "اللوحة الأصلية"sv, // ar
        "Αρχικό φύλλο"sv, // el
        "原始图幅"sv, // zh
        "برگ اصلی"sv, // fa
        "Изворни лист"sv, // sr
        "Původní list"sv, // cs
        "Foaia originală"sv, // ro
        "Eredeti lap"sv, // hu
    },
    {
        "Overlay"sv, // en
        "Superposición"sv, // es
        "Superposition"sv, // fr
        "Наложение"sv, // ru
        "Einblendung"sv, // de
        "Sobreposição"sv, // pt
        "Sovrapposizione"sv, // it
        "Overlay"sv, // nl
        "Overlegg"sv, // nb
        "Överlägg"sv, // sv
        "Peite"sv, // fi
        "重ね表示"sv, // ja
        "오버레이"sv, // ko
        "Nakładka"sv, // pl
        "Накладання"sv, // uk
        "Kaplama"sv, // tr
        "تراكب"sv, // ar
        "Επικάλυψη"sv, // el
        "叠加层"sv, // zh
        "همپوشانی"sv, // fa
        "Преклоп"sv, // sr
        "Překryv"sv, // cs
        "Suprapunere"sv, // ro
        "Fedvény"sv, // hu
    },
    {
        "Overview (generalized)"sv, // en
        "Vista general"sv, // es
        "Vue générale"sv, // fr
        "Обзор (обобщённый)"sv, // ru
        "Übersicht"sv, // de
        "Visão geral"sv, // pt
        "Panoramica"sv, // it
        "Overzicht"sv, // nl
        "Oversikt"sv, // nb
        "Översikt"sv, // sv
        "Yleiskuva"sv, // fi
        "概要"sv, // ja
        "개요"sv, // ko
        "Przegląd"sv, // pl
        "Огляд"sv, // uk
        "Genel görünüm"sv, // tr
        "نظرة عامة"sv, // ar
        "Επισκόπηση"sv, // el
        "概览"sv, // zh
        "نمای کلی"sv, // fa
        "Преглед"sv, // sr
        "Přehled"sv, // cs
        "Prezentare generală"sv, // ro
        "Áttekintés"sv, // hu
    },
    {
        "Overzoom"sv, // en
        "Zoom excesivo"sv, // es
        "Surzoom"sv, // fr
        "Сверхувеличение"sv, // ru
        "Überzoom"sv, // de
        "Zoom excessivo"sv, // pt
        "Zoom eccessivo"sv, // it
        "Overzoom"sv, // nl
        "Overzoom"sv, // nb
        "Överzoom"sv, // sv
        "Ylisuurennus"sv, // fi
        "過拡大"sv, // ja
        "과대 확대"sv, // ko
        "Nadmierny zoom"sv, // pl
        "Надмірне збільшення"sv, // uk
        "Aşırı büyütme"sv, // tr
        "تكبير مفرط"sv, // ar
        "Υπερμεγέθυνση"sv, // el
        "过度放大"sv, // zh
        "بزرگنمایی بیش از حد"sv, // fa
        "Прекомерно увећање"sv, // sr
        "Nadměrné zvětšení"sv, // cs
        "Mărire excesivă"sv, // ro
        "Túlnagyítás"sv, // hu
    },
    {
        "Own vessel"sv, // en
        "Barco propio"sv, // es
        "Mon bateau"sv, // fr
        "Своё судно"sv, // ru
        "Eigenes Schiff"sv, // de
        "Embarcação própria"sv, // pt
        "Propria imbarcazione"sv, // it
        "Eigen schip"sv, // nl
        "Eget fartøy"sv, // nb
        "Eget fartyg"sv, // sv
        "Oma alus"sv, // fi
        "自船"sv, // ja
        "자선"sv, // ko
        "Własny statek"sv, // pl
        "Власне судно"sv, // uk
        "Kendi gemim"sv, // tr
        "سفينتي"sv, // ar
        "Δικό μου σκάφος"sv, // el
        "本船"sv, // zh
        "شناور خودی"sv, // fa
        "Сопствено пловило"sv, // sr
        "Vlastní plavidlo"sv, // cs
        "Nava proprie"sv, // ro
        "Saját hajó"sv, // hu
    },
    {
        "Pan the chart to place an object under the center cursor"sv, // en
        "Desplace la carta para centrar un objeto bajo el cursor"sv, // es
        "Déplacer la carte pour placer un objet sous le curseur central"sv, // fr
        "Переместите карту так, чтобы объект оказался под курсором в центре"sv, // ru
        "Karte verschieben, bis das Objekt unter dem mittleren Cursor liegt"sv, // de
        "Mova a carta para colocar um objeto sob o cursor central"sv, // pt
        "Spostare la carta per posizionare un oggetto sotto il cursore centrale"sv, // it
        "Verschuif de kaart tot het object onder de middelste cursor ligt"sv, // nl
        "Flytt kartet for å plassere et objekt under midtmarkøren"sv, // nb
        "Flytta sjökortet så att ett objekt hamnar under mittmarkören"sv, // sv
        "Siirrä karttaa niin, että kohde on keskikohdistimen alla"sv, // fi
        "海図を動かして対象を中央カーソルに合わせてください"sv, // ja
        "해도를 움직여 객체를 중앙 커서에 맞추세요"sv, // ko
        "Przesuń mapę, aby umieścić obiekt pod środkowym kursorem"sv, // pl
        "Перемістіть карту, щоб об’єкт опинився під центральним курсором"sv, // uk
        "Nesneyi merkez imlecinin altına getirmek için haritayı kaydırın"sv, // tr
        "حرك الخريطة لوضع عنصر تحت المؤشر المركزي"sv, // ar
        "Μετακινήστε τον χάρτη ώστε το στοιχείο να βρεθεί κάτω από τον κεντρικό δείκτη"sv, // el
        "移动海图，将对象置于中心光标下"sv, // zh
        "نقشه را حرکت دهید تا شیء زیر نشانگر مرکزی قرار گیرد"sv, // fa
        "Померите карту да објекат буде испод средишњег курсора"sv, // sr
        "Posuňte mapu tak, aby byl objekt pod středovým kurzorem"sv, // cs
        "Deplasați harta pentru a plasa un obiect sub cursorul central"sv, // ro
        "Mozgassa a térképet, hogy az elem a középső kurzor alá kerüljön"sv, // hu
    },
    {
        "Peru raster"sv, // en
        "Perú ráster"sv, // es
        "Pérou raster"sv, // fr
        "Перу, растр"sv, // ru
        "Peru Raster"sv, // de
        "Peru raster"sv, // pt
        "Perù raster"sv, // it
        "Peru raster"sv, // nl
        "Peru raster"sv, // nb
        "Peru raster"sv, // sv
        "Peru rasteri"sv, // fi
        "ペルーラスター"sv, // ja
        "페루 래스터"sv, // ko
        "Peru raster"sv, // pl
        "Перу растр"sv, // uk
        "Peru raster"sv, // tr
        "بيرو النقطية"sv, // ar
        "Περού ράστερ"sv, // el
        "秘鲁栅格"sv, // zh
        "پرو شطرنجی"sv, // fa
        "Перу растер"sv, // sr
        "Peru rastr"sv, // cs
        "Peru raster"sv, // ro
        "Peru raszter"sv, // hu
    },
    {
        "Pick another chart or Reset"sv, // en
        "Elija otra carta o reinicie"sv, // es
        "Choisir une autre carte ou réinitialiser"sv, // fr
        "Выберите другую карту или нажмите «Сброс»"sv, // ru
        "Andere Karte wählen oder zurücksetzen"sv, // de
        "Escolha outra carta ou reponha"sv, // pt
        "Scegliere un’altra carta o azzerare"sv, // it
        "Kies een andere kaart of herstel"sv, // nl
        "Velg et annet kart eller nullstill"sv, // nb
        "Välj ett annat kort eller återställ"sv, // sv
        "Valitse toinen kartta tai palauta"sv, // fi
        "別の海図を選ぶかリセットしてください"sv, // ja
        "다른 해도를 선택하거나 초기화하세요"sv, // ko
        "Wybierz inną mapę lub zresetuj"sv, // pl
        "Виберіть іншу карту або скиньте"sv, // uk
        "Başka harita seçin veya sıfırlayın"sv, // tr
        "اختر خريطة أخرى أو أعد الضبط"sv, // ar
        "Επιλέξτε άλλο χάρτη ή κάντε επαναφορά"sv, // el
        "请选择其他海图或重置"sv, // zh
        "نقشه دیگری انتخاب یا بازنشانی کنید"sv, // fa
        "Изаберите другу карту или ресетујте"sv, // sr
        "Vyberte jinou mapu nebo obnovte výběr"sv, // cs
        "Alegeți altă hartă sau resetați"sv, // ro
        "Válasszon másik térképet vagy állítsa vissza"sv, // hu
    },
    {
        "Position unavailable"sv, // en
        "Posición no disponible"sv, // es
        "Position indisponible"sv, // fr
        "Позиция недоступна"sv, // ru
        "Position nicht verfügbar"sv, // de
        "Posição indisponível"sv, // pt
        "Posizione non disponibile"sv, // it
        "Positie niet beschikbaar"sv, // nl
        "Posisjon utilgjengelig"sv, // nb
        "Position saknas"sv, // sv
        "Sijainti puuttuu"sv, // fi
        "位置情報なし"sv, // ja
        "위치 사용 불가"sv, // ko
        "Pozycja niedostępna"sv, // pl
        "Позиція недоступна"sv, // uk
        "Konum yok"sv, // tr
        "الموقع غير متاح"sv, // ar
        "Θέση μη διαθέσιμη"sv, // el
        "位置不可用"sv, // zh
        "موقعیت در دسترس نیست"sv, // fa
        "Положај недоступан"sv, // sr
        "Poloha nedostupná"sv, // cs
        "Poziție indisponibilă"sv, // ro
        "Pozíció nem érhető el"sv, // hu
    },
    {
        "Prediction"sv, // en
        "Predicción"sv, // es
        "Prévision"sv, // fr
        "Прогноз"sv, // ru
        "Vorhersage"sv, // de
        "Previsão"sv, // pt
        "Previsione"sv, // it
        "Voorspelling"sv, // nl
        "Prognose"sv, // nb
        "Prognos"sv, // sv
        "Ennuste"sv, // fi
        "予測"sv, // ja
        "예측"sv, // ko
        "Prognoza"sv, // pl
        "Прогноз"sv, // uk
        "Tahmin"sv, // tr
        "التنبؤ"sv, // ar
        "Πρόβλεψη"sv, // el
        "预报"sv, // zh
        "پیش‌بینی"sv, // fa
        "Прогноза"sv, // sr
        "Předpověď"sv, // cs
        "Predicție"sv, // ro
        "Előrejelzés"sv, // hu
    },
    {
        "Preparing charts in the background"sv, // en
        "Preparando cartas en segundo plano"sv, // es
        "Préparation des cartes en arrière-plan"sv, // fr
        "Фоновая подготовка карт"sv, // ru
        "Karten werden im Hintergrund vorbereitet"sv, // de
        "Preparando cartas em segundo plano"sv, // pt
        "Preparazione carte in background"sv, // it
        "Kaarten op de achtergrond voorbereiden"sv, // nl
        "Forbereder kart i bakgrunnen"sv, // nb
        "Förbereder sjökort i bakgrunden"sv, // sv
        "Valmistellaan karttoja taustalla"sv, // fi
        "バックグラウンドで海図を準備中"sv, // ja
        "백그라운드에서 해도 준비 중"sv, // ko
        "Przygotowanie map w tle"sv, // pl
        "Фонова підготовка карт"sv, // uk
        "Haritalar arka planda hazırlanıyor"sv, // tr
        "إعداد الخرائط في الخلفية"sv, // ar
        "Προετοιμασία χαρτών στο παρασκήνιο"sv, // el
        "正在后台准备海图"sv, // zh
        "آماده‌سازی نقشه در پس‌زمینه"sv, // fa
        "Припрема карата у позадини"sv, // sr
        "Příprava map na pozadí"sv, // cs
        "Pregătire hărți în fundal"sv, // ro
        "Térképek előkészítése a háttérben"sv, // hu
    },
    {
        "Providers"sv, // en
        "Proveedores"sv, // es
        "Fournisseurs"sv, // fr
        "Источники"sv, // ru
        "Anbieter"sv, // de
        "Provedores"sv, // pt
        "Fornitori"sv, // it
        "Aanbieders"sv, // nl
        "Tilbydere"sv, // nb
        "Leverantörer"sv, // sv
        "Tarjoajat"sv, // fi
        "提供元"sv, // ja
        "제공자"sv, // ko
        "Dostawcy"sv, // pl
        "Джерела"sv, // uk
        "Sağlayıcılar"sv, // tr
        "المزودون"sv, // ar
        "Πάροχοι"sv, // el
        "提供方"sv, // zh
        "ارائه‌دهندگان"sv, // fa
        "Извори"sv, // sr
        "Poskytovatelé"sv, // cs
        "Furnizori"sv, // ro
        "Szolgáltatók"sv, // hu
    },
    {
        "Quilt"sv, // en
        "Mosaico"sv, // es
        "Mosaïque"sv, // fr
        "Мозаика"sv, // ru
        "Mosaik"sv, // de
        "Mosaico"sv, // pt
        "Mosaico"sv, // it
        "Mozaïek"sv, // nl
        "Mosaikk"sv, // nb
        "Mosaik"sv, // sv
        "Mosaiikki"sv, // fi
        "合成"sv, // ja
        "모자이크"sv, // ko
        "Mozaika"sv, // pl
        "Мозаїка"sv, // uk
        "Mozaik"sv, // tr
        "فسيفساء"sv, // ar
        "Μωσαϊκό"sv, // el
        "拼接"sv, // zh
        "ترکیب"sv, // fa
        "Мозаик"sv, // sr
        "Mozaika"sv, // cs
        "Mozaic"sv, // ro
        "Mozaik"sv, // hu
    },
    {
        "Raster"sv, // en
        "Ráster"sv, // es
        "Raster"sv, // fr
        "Растр"sv, // ru
        "Raster"sv, // de
        "Raster"sv, // pt
        "Raster"sv, // it
        "Raster"sv, // nl
        "Raster"sv, // nb
        "Raster"sv, // sv
        "Rasteri"sv, // fi
        "ラスター"sv, // ja
        "래스터"sv, // ko
        "Raster"sv, // pl
        "Растр"sv, // uk
        "Raster"sv, // tr
        "نقطي"sv, // ar
        "Ψηφιδωτό"sv, // el
        "栅格"sv, // zh
        "رستری"sv, // fa
        "Растер"sv, // sr
        "Rastr"sv, // cs
        "Raster"sv, // ro
        "Raszter"sv, // hu
    },
    {
        "Reduced"sv, // en
        "Reducido"sv, // es
        "Réduit"sv, // fr
        "Сокращённая"sv, // ru
        "Reduziert"sv, // de
        "Reduzido"sv, // pt
        "Ridotto"sv, // it
        "Beperkt"sv, // nl
        "Redusert"sv, // nb
        "Reducerad"sv, // sv
        "Suppea"sv, // fi
        "簡略"sv, // ja
        "간략"sv, // ko
        "Ograniczona"sv, // pl
        "Скорочена"sv, // uk
        "Azaltılmış"sv, // tr
        "مختصرة"sv, // ar
        "Μειωμένη"sv, // el
        "精简"sv, // zh
        "کاهش‌یافته"sv, // fa
        "Смањена"sv, // sr
        "Omezená"sv, // cs
        "Redus"sv, // ro
        "Csökkentett"sv, // hu
    },
    {
        "Reference"sv, // en
        "Referencia"sv, // es
        "Référence"sv, // fr
        "Опорная карта"sv, // ru
        "Referenz"sv, // de
        "Referência"sv, // pt
        "Riferimento"sv, // it
        "Referentie"sv, // nl
        "Referanse"sv, // nb
        "Referens"sv, // sv
        "Viite"sv, // fi
        "基準"sv, // ja
        "기준"sv, // ko
        "Odniesienie"sv, // pl
        "Опорна карта"sv, // uk
        "Referans"sv, // tr
        "المرجع"sv, // ar
        "Αναφορά"sv, // el
        "参考"sv, // zh
        "مرجع"sv, // fa
        "Референца"sv, // sr
        "Reference"sv, // cs
        "Referință"sv, // ro
        "Hivatkozás"sv, // hu
    },
    {
        "Relief"sv, // en
        "Relieve"sv, // es
        "Relief"sv, // fr
        "Рельеф"sv, // ru
        "Relief"sv, // de
        "Relevo"sv, // pt
        "Rilievo"sv, // it
        "Reliëf"sv, // nl
        "Relieff"sv, // nb
        "Relief"sv, // sv
        "Maasto"sv, // fi
        "地形"sv, // ja
        "지형"sv, // ko
        "Rzeźba"sv, // pl
        "Рельєф"sv, // uk
        "Arazi"sv, // tr
        "التضاريس"sv, // ar
        "Ανάγλυφο"sv, // el
        "地形"sv, // zh
        "ناهمواری"sv, // fa
        "Рељеф"sv, // sr
        "Reliéf"sv, // cs
        "Relief"sv, // ro
        "Domborzat"sv, // hu
    },
    {
        "Relief unavailable"sv, // en
        "Relieve no disponible"sv, // es
        "Relief indisponible"sv, // fr
        "Рельеф недоступен"sv, // ru
        "Relief nicht verfügbar"sv, // de
        "Relevo indisponível"sv, // pt
        "Rilievo non disponibile"sv, // it
        "Reliëf niet beschikbaar"sv, // nl
        "Relieff utilgjengelig"sv, // nb
        "Relief saknas"sv, // sv
        "Maastoa ei saatavilla"sv, // fi
        "地形利用不可"sv, // ja
        "지형 사용 불가"sv, // ko
        "Rzeźba niedostępna"sv, // pl
        "Рельєф недоступний"sv, // uk
        "Arazi yok"sv, // tr
        "التضاريس غير متاحة"sv, // ar
        "Μη διαθέσιμο ανάγλυφο"sv, // el
        "地形不可用"sv, // zh
        "ناهمواری در دسترس نیست"sv, // fa
        "Рељеф недоступан"sv, // sr
        "Reliéf nedostupný"sv, // cs
        "Relief indisponibil"sv, // ro
        "Domborzat nem érhető el"sv, // hu
    },
    {
        "Replaced"sv, // en
        "Sustituida"sv, // es
        "Remplacée"sv, // fr
        "Заменена"sv, // ru
        "Ersetzt"sv, // de
        "Substituída"sv, // pt
        "Sostituita"sv, // it
        "Vervangen"sv, // nl
        "Erstattet"sv, // nb
        "Ersatt"sv, // 
        "Korvattu"sv, // fi
        "置換済み"sv, // ja
        "대체됨"sv, // ko
        "Zastąpiona"sv, // pl
        "Замінена"sv, // uk
        "Değiştirildi"sv, // tr
        "مستبدلة"sv, // ar
        "Αντικαταστάθηκε"sv, // el
        "已替换"sv, // zh
        "جایگزین شده"sv, // fa
        "Замењена"sv, // sr
        "Nahrazena"sv, // cs
        "Înlocuită"sv, // ro
        "Lecserélve"sv, // hu
    },
    {
        "Requested"sv, // en
        "Solicitado"sv, // es
        "Demandé"sv, // fr
        "Запрошено"sv, // ru
        "Angefordert"sv, // de
        "Solicitado"sv, // pt
        "Richiesto"sv, // it
        "Gevraagd"sv, // nl
        "Forespurt"sv, // nb
        "Begärd"sv, // sv
        "Pyydetty"sv, // fi
        "要求値"sv, // ja
        "요청"sv, // ko
        "Żądane"sv, // pl
        "Запитано"sv, // uk
        "İstenen"sv, // tr
        "المطلوب"sv, // ar
        "Αίτημα"sv, // el
        "请求值"sv, // zh
        "درخواستی"sv, // fa
        "Тражено"sv, // sr
        "Požadováno"sv, // cs
        "Solicitat"sv, // ro
        "Kért"sv, // hu
    },
    {
        "Reset"sv, // en
        "Reiniciar"sv, // es
        "Réinit."sv, // fr
        "Сброс"sv, // ru
        "Zurücksetzen"sv, // de
        "Repor"sv, // pt
        "Azzera"sv, // it
        "Herstel"sv, // nl
        "Nullstill"sv, // nb
        "Återställ"sv, // sv
        "Palauta"sv, // fi
        "リセット"sv, // ja
        "초기화"sv, // ko
        "Reset"sv, // pl
        "Скинути"sv, // uk
        "Sıfırla"sv, // tr
        "إعادة ضبط"sv, // ar
        "Επαναφ."sv, // el
        "重置"sv, // zh
        "بازنشانی"sv, // fa
        "Ресетуј"sv, // sr
        "Obnovit"sv, // cs
        "Reset"sv, // ro
        "Alaphelyzet"sv, // hu
    },
    {
        "Rotation"sv, // en
        "Rotación"sv, // es
        "Rotation"sv, // fr
        "Поворот"sv, // ru
        "Drehung"sv, // de
        "Rotação"sv, // pt
        "Rotazione"sv, // it
        "Rotatie"sv, // nl
        "Rotasjon"sv, // nb
        "Rotation"sv, // sv
        "Kierto"sv, // fi
        "回転"sv, // ja
        "회전"sv, // ko
        "Obrót"sv, // pl
        "Поворот"sv, // uk
        "Dönüş"sv, // tr
        "الدوران"sv, // ar
        "Περιστροφή"sv, // el
        "旋转"sv, // zh
        "چرخش"sv, // fa
        "Ротација"sv, // sr
        "Otočení"sv, // cs
        "Rotire"sv, // ro
        "Forgatás"sv, // hu
    },
    {
        "S-101 portrayal missing"sv, // en
        "Falta la presentación S-101"sv, // es
        "Présentation S-101 absente"sv, // fr
        "Нет отображения S-101"sv, // ru
        "S-101-Darstellung fehlt"sv, // de
        "Falta a apresentação S-101"sv, // pt
        "Manca la presentazione S-101"sv, // it
        "S-101-weergave ontbreekt"sv, // nl
        "S-101-visning mangler"sv, // nb
        "S-101-presentation saknas"sv, // sv
        "S-101-esitystapa puuttuu"sv, // fi
        "S-101表示がありません"sv, // ja
        "S-101 표시 없음"sv, // ko
        "Brak prezentacji S-101"sv, // pl
        "Немає відображення S-101"sv, // uk
        "S-101 gösterimi eksik"sv, // tr
        "عرض S-101 غير متوفر"sv, // ar
        "Λείπει η απεικόνιση S-101"sv, // el
        "缺少 S-101 显示方案"sv, // zh
        "نمایش S-101 موجود نیست"sv, // fa
        "Nedostaje S-101 prikaz"sv, // sr
        "Chybí zobrazení S-101"sv, // cs
        "Lipsește prezentarea S-101"sv, // ro
        "Hiányzik az S-101 megjelenítés"sv, // hu
    },
    {
        "Safety change failed"sv, // en
        "Error al cambiar seguridad"sv, // es
        "Échec du réglage de sécurité"sv, // fr
        "Ошибка смены параметров безопасности"sv, // ru
        "Sicherheitsänderung fehlgeschlagen"sv, // de
        "Falha na alteração de segurança"sv, // pt
        "Modifica sicurezza fallita"sv, // it
        "Veiligheidswijziging mislukt"sv, // nl
        "Sikkerhetsendring feilet"sv, // nb
        "Säkerhetsändring misslyckades"sv, // sv
        "Turvamuutos epäonnistui"sv, // fi
        "安全設定変更失敗"sv, // ja
        "안전 설정 변경 실패"sv, // ko
        "Błąd zmiany zabezpieczeń"sv, // pl
        "Помилка зміни безпеки"sv, // uk
        "Emniyet değişikliği başarısız"sv, // tr
        "فشل تغيير الأمان"sv, // ar
        "Αποτυχία αλλαγής ασφαλείας"sv, // el
        "安全设置更改失败"sv, // zh
        "تغییر ایمنی ناموفق"sv, // fa
        "Грешка промене безбедности"sv, // sr
        "Změna bezpečnosti selhala"sv, // cs
        "Modificare de siguranță eșuată"sv, // ro
        "Sikertelen biztonsági módosítás"sv, // hu
    },
    {
        "Safety change pending"sv, // en
        "Cambio de seguridad pendiente"sv, // es
        "Sécurité en attente"sv, // fr
        "Изменение безопасности ожидается"sv, // ru
        "Sicherheitsänderung ausstehend"sv, // de
        "Alteração de segurança pendente"sv, // pt
        "Modifica sicurezza in attesa"sv, // it
        "Veiligheidswijziging in afwachting"sv, // nl
        "Venter på sikkerhetsendring"sv, // nb
        "Väntar på säkerhetsändring"sv, // sv
        "Turvamuutos odottaa"sv, // fi
        "安全設定変更待ち"sv, // ja
        "안전 설정 변경 대기"sv, // ko
        "Oczekiwanie na zmianę zabezpieczeń"sv, // pl
        "Зміна безпеки очікується"sv, // uk
        "Emniyet değişikliği bekliyor"sv, // tr
        "تغيير الأمان معلق"sv, // ar
        "Εκκρεμεί αλλαγή ασφαλείας"sv, // el
        "安全设置等待生效"sv, // zh
        "تغییر ایمنی در انتظار"sv, // fa
        "Промена безбедности чека"sv, // sr
        "Čeká se na změnu bezpečnosti"sv, // cs
        "Modificare de siguranță în așteptare"sv, // ro
        "Függő biztonsági módosítás"sv, // hu
    },
    {
        "Safety contour"sv, // en
        "Isóbata de seguridad"sv, // es
        "Isobathe de sécurité"sv, // fr
        "Безопасная изобата"sv, // ru
        "Sicherheitskontur"sv, // de
        "Isóbata de segurança"sv, // pt
        "Isobata di sicurezza"sv, // it
        "Veiligheidscontour"sv, // nl
        "Sikkerhetskontur"sv, // nb
        "Säkerhetskontur"sv, // sv
        "Turvakäyrä"sv, // fi
        "安全等深線"sv, // ja
        "안전 등심선"sv, // ko
        "Izobata bezpieczeństwa"sv, // pl
        "Безпечна ізобата"sv, // uk
        "Emniyet konturu"sv, // tr
        "خط عمق الأمان"sv, // ar
        "Ισοβαθής ασφαλείας"sv, // el
        "安全等深线"sv, // zh
        "خط عمق ایمن"sv, // fa
        "Безбедносна изобата"sv, // sr
        "Bezpečnostní izobata"sv, // cs
        "Izobată de siguranță"sv, // ro
        "Biztonsági mélységvonal"sv, // hu
    },
    {
        "Safety depth"sv, // en
        "Profundidad de seguridad"sv, // es
        "Profondeur de sécurité"sv, // fr
        "Безопасная глубина"sv, // ru
        "Sicherheitstiefe"sv, // de
        "Profundidade de segurança"sv, // pt
        "Profondità di sicurezza"sv, // it
        "Veilige diepte"sv, // nl
        "Sikkerhetsdybde"sv, // nb
        "Säkerhetsdjup"sv, // sv
        "Turvasyvyys"sv, // fi
        "安全水深"sv, // ja
        "안전 수심"sv, // ko
        "Bezpieczna głębokość"sv, // pl
        "Безпечна глибина"sv, // uk
        "Emniyet derinliği"sv, // tr
        "عمق الأمان"sv, // ar
        "Βάθος ασφαλείας"sv, // el
        "安全水深"sv, // zh
        "عمق ایمن"sv, // fa
        "Безбедна дубина"sv, // sr
        "Bezpečná hloubka"sv, // cs
        "Adâncime de siguranță"sv, // ro
        "Biztonsági mélység"sv, // hu
    },
    {
        "Scale"sv, // en
        "Escala"sv, // es
        "Échelle"sv, // fr
        "Масштаб"sv, // ru
        "Maßstab"sv, // de
        "Escala"sv, // pt
        "Scala"sv, // it
        "Schaal"sv, // nl
        "Målestokk"sv, // nb
        "Skala"sv, // sv
        "Mittakaava"sv, // fi
        "縮尺"sv, // ja
        "축척"sv, // ko
        "Skala"sv, // pl
        "Масштаб"sv, // uk
        "Ölçek"sv, // tr
        "المقياس"sv, // ar
        "Κλίμακα"sv, // el
        "比例尺"sv, // zh
        "مقیاس"sv, // fa
        "Размера"sv, // sr
        "Měřítko"sv, // cs
        "Scară"sv, // ro
        "Méretarány"sv, // hu
    },
    {
        "Scale unknown"sv, // en
        "Escala desconocida"sv, // es
        "Échelle inconnue"sv, // fr
        "Масштаб неизвестен"sv, // ru
        "Maßstab unbekannt"sv, // de
        "Escala desconhecida"sv, // pt
        "Scala sconosciuta"sv, // it
        "Schaal onbekend"sv, // nl
        "Ukjent målestokk"sv, // nb
        "Okänd skala"sv, // sv
        "Tuntematon mittakaava"sv, // fi
        "縮尺不明"sv, // ja
        "축척 미상"sv, // ko
        "Skala nieznana"sv, // pl
        "Масштаб невідомий"sv, // uk
        "Ölçek bilinmiyor"sv, // tr
        "المقياس مجهول"sv, // ar
        "Άγνωστη κλίμακα"sv, // el
        "比例尺未知"sv, // zh
        "مقیاس نامشخص"sv, // fa
        "Непозната размера"sv, // sr
        "Neznámé měřítko"sv, // cs
        "Scară necunoscută"sv, // ro
        "Ismeretlen méretarány"sv, // hu
    },
    {
        "Seabed exaggeration"sv, // en
        "Exageración del fondo"sv, // es
        "Exagération du fond"sv, // fr
        "Усиление глубин"sv, // ru
        "Tiefenüberhöhung"sv, // de
        "Exagero do fundo"sv, // pt
        "Esagerazione fondale"sv, // it
        "Dieptevergroting"sv, // nl
        "Dybdeforsterkning"sv, // nb
        "Djupförstärkning"sv, // sv
        "Syvyyskerroin"sv, // fi
        "海底強調"sv, // ja
        "해저 과장"sv, // ko
        "Skala głębokości"sv, // pl
        "Посилення глибин"sv, // uk
        "Derinlik abartısı"sv, // tr
        "تضخيم العمق"sv, // ar
        "Ενίσχυση βάθους"sv, // el
        "海底夸张系数"sv, // zh
        "بزرگنمایی عمق"sv, // fa
        "Појачање дубине"sv, // sr
        "Zvýraznění hloubky"sv, // cs
        "Exagerare fund"sv, // ro
        "Mélységi szorzó"sv, // hu
    },
    {
        "Seabed relief"sv, // en
        "Relieve marino"sv, // es
        "Relief sous-marin"sv, // fr
        "Рельеф дна"sv, // ru
        "Meeresboden"sv, // de
        "Relevo submarino"sv, // pt
        "Rilievo del fondale"sv, // it
        "Zeebodemreliëf"sv, // nl
        "Havbunn"sv, // nb
        "Havsbotten"sv, // sv
        "Merenpohja"sv, // fi
        "海底地形"sv, // ja
        "해저 지형"sv, // ko
        "Rzeźba dna"sv, // pl
        "Рельєф дна"sv, // uk
        "Deniz tabanı"sv, // tr
        "تضاريس القاع"sv, // ar
        "Ανάγλυφο βυθού"sv, // el
        "海底地形"sv, // zh
        "ناهمواری بستر"sv, // fa
        "Рељеф дна"sv, // sr
        "Reliéf dna"sv, // cs
        "Relief submarin"sv, // ro
        "Tengerfenék"sv, // hu
    },
    {
        "Shaded"sv, // en
        "Sombreado"sv, // es
        "Ombré"sv, // fr
        "С тенями"sv, // ru
        "Schattiert"sv, // de
        "Sombreado"sv, // pt
        "Ombreggiato"sv, // it
        "Schaduw"sv, // nl
        "Skyggelagt"sv, // nb
        "Skuggad"sv, // sv
        "Varjostettu"sv, // fi
        "陰影"sv, // ja
        "음영"sv, // ko
        "Cieniowanie"sv, // pl
        "З тінями"sv, // uk
        "Gölgeli"sv, // tr
        "مظلل"sv, // ar
        "Σκιασμένο"sv, // el
        "晕渲"sv, // zh
        "سایه‌دار"sv, // fa
        "Сенчено"sv, // sr
        "Stínovaný"sv, // cs
        "Umbrit"sv, // ro
        "Árnyékolt"sv, // hu
    },
    {
        "Shaded relief"sv, // en
        "Relieve sombreado"sv, // es
        "Relief ombré"sv, // fr
        "Теневой рельеф"sv, // ru
        "Schattiertes Relief"sv, // de
        "Relevo sombreado"sv, // pt
        "Rilievo ombreggiato"sv, // it
        "Schaduwreliëf"sv, // nl
        "Skyggerelieff"sv, // nb
        "Skuggrelief"sv, // sv
        "Varjostettu maasto"sv, // fi
        "陰影地形"sv, // ja
        "음영 지형"sv, // ko
        "Cieniowana rzeźba"sv, // pl
        "Тіньовий рельєф"sv, // uk
        "Gölgeli arazi"sv, // tr
        "تضاريس مظللة"sv, // ar
        "Σκιασμένο ανάγλυφο"sv, // el
        "晕渲地形"sv, // zh
        "ناهمواری سایه‌دار"sv, // fa
        "Сенчени рељеф"sv, // sr
        "Stínovaný reliéf"sv, // cs
        "Relief umbrit"sv, // ro
        "Árnyékolt domborzat"sv, // hu
    },
    {
        "Shading strength"sv, // en
        "Intensidad de sombra"sv, // es
        "Intensité des ombres"sv, // fr
        "Интенсивность теней"sv, // ru
        "Schattenstärke"sv, // de
        "Intensidade da sombra"sv, // pt
        "Intensità ombre"sv, // it
        "Schaduwsterkte"sv, // nl
        "Skyggestyrke"sv, // nb
        "Skuggstyrka"sv, // sv
        "Varjostuksen vahvuus"sv, // fi
        "陰影の強さ"sv, // ja
        "음영 강도"sv, // ko
        "Siła cieniowania"sv, // pl
        "Інтенсивність тіні"sv, // uk
        "Gölge gücü"sv, // tr
        "شدة الظل"sv, // ar
        "Ένταση σκιάς"sv, // el
        "阴影强度"sv, // zh
        "شدت سایه"sv, // fa
        "Јачина сенке"sv, // sr
        "Síla stínu"sv, // cs
        "Intensitate umbră"sv, // ro
        "Árnyék erőssége"sv, // hu
    },
    {
        "Show"sv, // en
        "Mostrar"sv, // es
        "Afficher"sv, // fr
        "Показать"sv, // ru
        "Zeigen"sv, // de
        "Mostrar"sv, // pt
        "Mostra"sv, // it
        "Tonen"sv, // nl
        "Vis"sv, // nb
        "Visa"sv, // sv
        "Näytä"sv, // fi
        "表示"sv, // ja
        "표시"sv, // ko
        "Pokaż"sv, // pl
        "Показати"sv, // uk
        "Göster"sv, // tr
        "إظهار"sv, // ar
        "Εμφάνιση"sv, // el
        "显示"sv, // zh
        "نمایش"sv, // fa
        "Прикажи"sv, // sr
        "Ukázat"sv, // cs
        "Arată"sv, // ro
        "Mutat"sv, // hu
    },
    {
        "Show all"sv, // en
        "Ver todo"sv, // es
        "Tout voir"sv, // fr
        "Все слои"sv, // ru
        "Alle zeigen"sv, // de
        "Ver tudo"sv, // pt
        "Mostra tutti"sv, // it
        "Toon alles"sv, // nl
        "Vis alle"sv, // nb
        "Visa alla"sv, // sv
        "Näytä kaikki"sv, // fi
        "すべて表示"sv, // ja
        "모두 표시"sv, // ko
        "Pokaż całość"sv, // pl
        "Показати всі"sv, // uk
        "Tümünü aç"sv, // tr
        "إظهار الكل"sv, // ar
        "Προβολή όλων"sv, // el
        "全部显示"sv, // zh
        "نمایش همه"sv, // fa
        "Прикажи све"sv, // sr
        "Ukázat vše"sv, // cs
        "Arată tot"sv, // ro
        "Mindet mutat"sv, // hu
    },
    {
        "Shown"sv, // en
        "Visible"sv, // es
        "Visible"sv, // fr
        "Виден"sv, // ru
        "Sichtbar"sv, // de
        "Visível"sv, // pt
        "Visibile"sv, // it
        "Zichtbaar"sv, // nl
        "Synlig"sv, // nb
        "Visas"sv, // sv
        "Näkyy"sv, // fi
        "表示"sv, // ja
        "표시"sv, // ko
        "Widoczna"sv, // pl
        "Видно"sv, // uk
        "Görünür"sv, // tr
        "ظاهرة"sv, // ar
        "Ορατό"sv, // el
        "显示"sv, // zh
        "نمایان"sv, // fa
        "Видљив"sv, // sr
        "Viditelná"sv, // cs
        "Vizibil"sv, // ro
        "Látható"sv, // hu
    },
    {
        "Simplified symbols. Go online and run:"sv, // en
        "Símbolos simplificados. Con conexión, ejecute:"sv, // es
        "Symboles simplifiés. En ligne, lancez :"sv, // fr
        "Упрощённые знаки. Подключитесь к сети и запустите:"sv, // ru
        "Vereinfachte Symbole. Online ausführen:"sv, // de
        "Símbolos simplificados. Com ligação, execute:"sv, // pt
        "Simboli semplificati. Online, eseguire:"sv, // it
        "Vereenvoudigde symbolen. Voer online uit:"sv, // nl
        "Forenklede symboler. Kjør med nettilgang:"sv, // nb
        "Förenklade symboler. Kör med nätanslutning:"sv, // sv
        "Yksinkertaistetut symbolit. Suorita verkossa:"sv, // fi
        "簡略記号です。オンラインで実行:"sv, // ja
        "간략 기호입니다. 온라인에서 실행:"sv, // ko
        "Uproszczone symbole. Online uruchom:"sv, // pl
        "Спрощені знаки. Підключіться до мережі й запустіть:"sv, // uk
        "Basitleştirilmiş semboller. Çevrimiçiyken çalıştırın:"sv, // tr
        "رموز مبسطة. اتصل بالإنترنت وشغّل:"sv, // ar
        "Απλοποιημένα σύμβολα. Με σύνδεση, εκτελέστε:"sv, // el
        "当前为简化符号。请联网运行："sv, // zh
        "نمادهای ساده‌شده. آنلاین شوید و اجرا کنید:"sv, // fa
        "Pojednostavljeni simboli. Na mreži pokrenite:"sv, // sr
        "Zjednodušené značky. Online spusťte:"sv, // cs
        "Simboluri simplificate. Online, rulați:"sv, // ro
        "Egyszerűsített jelek. Online futtassa:"sv, // hu
    },
    {
        "Some charts could not be loaded"sv, // en
        "Algunas cartas no se pudieron cargar"sv, // es
        "Certaines cartes n’ont pas pu être chargées"sv, // fr
        "Часть карт не загружена"sv, // ru
        "Einige Karten konnten nicht geladen werden"sv, // de
        "Algumas cartas não foram carregadas"sv, // pt
        "Alcune carte non sono state caricate"sv, // it
        "Enkele kaarten konden niet worden geladen"sv, // nl
        "Noen kart kunne ikke lastes"sv, // nb
        "Vissa sjökort kunde inte läsas in"sv, // sv
        "Osa kartoista jäi lataamatta"sv, // fi
        "一部の海図を読み込めません"sv, // ja
        "일부 해도를 불러올 수 없음"sv, // ko
        "Nie załadowano części map"sv, // pl
        "Частину карт не завантажено"sv, // uk
        "Bazı haritalar yüklenemedi"sv, // tr
        "تعذر تحميل بعض الخرائط"sv, // ar
        "Μερικοί χάρτες δεν φορτώθηκαν"sv, // el
        "部分海图加载失败"sv, // zh
        "برخی نقشه‌ها بارگذاری نشدند"sv, // fa
        "Неке карте нису учитане"sv, // sr
        "Některé mapy se nenačetly"sv, // cs
        "Unele hărți nu s-au încărcat"sv, // ro
        "Néhány térkép nem tölthető be"sv, // hu
    },
    {
        "Sounding units"sv, // en
        "Unidades de sonda"sv, // es
        "Unités de sonde"sv, // fr
        "Единицы глубин"sv, // ru
        "Tiefeneinheiten"sv, // de
        "Unidades de sondagem"sv, // pt
        "Unità scandagli"sv, // it
        "Diepte-eenheden"sv, // nl
        "Dybdeenheter"sv, // nb
        "Djupenheter"sv, // sv
        "Syvyysyksiköt"sv, // fi
        "水深単位"sv, // ja
        "수심 단위"sv, // ko
        "Jednostki głębokości"sv, // pl
        "Одиниці глибин"sv, // uk
        "Derinlik birimleri"sv, // tr
        "وحدات العمق"sv, // ar
        "Μονάδες βάθους"sv, // el
        "水深单位"sv, // zh
        "واحدهای عمق"sv, // fa
        "Јединице дубине"sv, // sr
        "Jednotky hloubky"sv, // cs
        "Unități de adâncime"sv, // ro
        "Mélységegységek"sv, // hu
    },
    {
        "Standard"sv, // en
        "Estándar"sv, // es
        "Standard"sv, // fr
        "Стандартная"sv, // ru
        "Standard"sv, // de
        "Padrão"sv, // pt
        "Standard"sv, // it
        "Standaard"sv, // nl
        "Standard"sv, // nb
        "Standard"sv, // sv
        "Vakio"sv, // fi
        "標準"sv, // ja
        "표준"sv, // ko
        "Standardowa"sv, // pl
        "Стандартна"sv, // uk
        "Standart"sv, // tr
        "قياسية"sv, // ar
        "Τυπική"sv, // el
        "标准"sv, // zh
        "استاندارد"sv, // fa
        "Стандардна"sv, // sr
        "Standardní"sv, // cs
        "Standard"sv, // ro
        "Szokásos"sv, // hu
    },
    {
        "Standard nautical chart"sv, // en
        "Carta náutica estándar"sv, // es
        "Carte marine standard"sv, // fr
        "Стандартная морская карта"sv, // ru
        "Standardseekarte"sv, // de
        "Carta náutica padrão"sv, // pt
        "Carta nautica standard"sv, // it
        "Standaard zeekaart"sv, // nl
        "Standard sjøkart"sv, // nb
        "Standardsjökort"sv, // sv
        "Tavallinen merikartta"sv, // fi
        "標準海図"sv, // ja
        "표준 해도"sv, // ko
        "Standardowa mapa morska"sv, // pl
        "Стандартна морська карта"sv, // uk
        "Standart deniz haritası"sv, // tr
        "خريطة بحرية قياسية"sv, // ar
        "Τυπικός ναυτικός χάρτης"sv, // el
        "标准海图"sv, // zh
        "نقشه دریایی استاندارد"sv, // fa
        "Стандардна поморска карта"sv, // sr
        "Standardní námořní mapa"sv, // cs
        "Hartă nautică standard"sv, // ro
        "Normál tengeri térkép"sv, // hu
    },
    {
        "Starting view"sv, // en
        "Vista inicial"sv, // es
        "Vue de départ"sv, // fr
        "Начальный вид"sv, // ru
        "Startansicht"sv, // de
        "Vista inicial"sv, // pt
        "Vista iniziale"sv, // it
        "Beginweergave"sv, // nl
        "Startvisning"sv, // nb
        "Startvy"sv, // sv
        "Aloitusnäkymä"sv, // fi
        "初期表示"sv, // ja
        "시작 화면"sv, // ko
        "Widok początkowy"sv, // pl
        "Початковий вигляд"sv, // uk
        "Başlangıç görünümü"sv, // tr
        "العرض الأولي"sv, // ar
        "Αρχική προβολή"sv, // el
        "初始视图"sv, // zh
        "نمای آغازین"sv, // fa
        "Почетни приказ"sv, // sr
        "Výchozí pohled"sv, // cs
        "Vedere inițială"sv, // ro
        "Kezdő nézet"sv, // hu
    },
    {
        "Stations pending"sv, // en
        "Estaciones pendientes"sv, // es
        "Stations en attente"sv, // fr
        "Ожидание станций"sv, // ru
        "Stationen ausstehend"sv, // de
        "Estações pendentes"sv, // pt
        "Stazioni in attesa"sv, // it
        "Stations in afwachting"sv, // nl
        "Venter på stasjoner"sv, // nb
        "Väntar på stationer"sv, // sv
        "Odotetaan asemia"sv, // fi
        "観測所待機中"sv, // ja
        "관측소 대기 중"sv, // ko
        "Oczekiwanie na stacje"sv, // pl
        "Очікування станцій"sv, // uk
        "İstasyonlar bekleniyor"sv, // tr
        "انتظار المحطات"sv, // ar
        "Αναμονή σταθμών"sv, // el
        "等待站点"sv, // zh
        "در انتظار ایستگاه‌ها"sv, // fa
        "Чекање станица"sv, // sr
        "Čekání na stanice"sv, // cs
        "Stații în așteptare"sv, // ro
        "Várakozás állomásokra"sv, // hu
    },
    {
        "Status"sv, // en
        "Estado"sv, // es
        "État"sv, // fr
        "Состояние"sv, // ru
        "Status"sv, // de
        "Estado"sv, // pt
        "Stato"sv, // it
        "Status"sv, // nl
        "Status"sv, // nb
        "Status"sv, // sv
        "Tila"sv, // fi
        "状態"sv, // ja
        "상태"sv, // ko
        "Stan"sv, // pl
        "Стан"sv, // uk
        "Durum"sv, // tr
        "الحالة"sv, // ar
        "Κατάσταση"sv, // el
        "状态"sv, // zh
        "وضعیت"sv, // fa
        "Стање"sv, // sr
        "Stav"sv, // cs
        "Stare"sv, // ro
        "Állapot"sv, // hu
    },
    {
        "Status bar"sv, // en
        "Barra de estado"sv, // es
        "Barre d’état"sv, // fr
        "Строка состояния"sv, // ru
        "Statusleiste"sv, // de
        "Barra de estado"sv, // pt
        "Barra di stato"sv, // it
        "Statusbalk"sv, // nl
        "Statuslinje"sv, // nb
        "Statusrad"sv, // sv
        "Tilarivi"sv, // fi
        "ステータスバー"sv, // ja
        "상태 표시줄"sv, // ko
        "Pasek stanu"sv, // pl
        "Рядок стану"sv, // uk
        "Durum çubuğu"sv, // tr
        "شريط الحالة"sv, // ar
        "Γραμμή κατάστασης"sv, // el
        "状态栏"sv, // zh
        "نوار وضعیت"sv, // fa
        "Статусна трака"sv, // sr
        "Stavový řádek"sv, // cs
        "Bară de stare"sv, // ro
        "Állapotsor"sv, // hu
    },
    {
        "Tap the chart to set the mark"sv, // en
        "Toque la carta para situar la marca"sv, // es
        "Touchez la carte pour placer la marque"sv, // fr
        "Коснитесь карты, чтобы поставить метку"sv, // ru
        "Karte antippen, um die Marke zu setzen"sv, // de
        "Toque na carta para colocar a marca"sv, // pt
        "Tocca la carta per mettere il segno"sv, // it
        "Tik op de kaart om te markeren"sv, // nl
        "Trykk på kartet for å sette merket"sv, // nb
        "Tryck på sjökortet för att sätta märket"sv, // sv
        "Aseta merkki napauttamalla karttaa"sv, // fi
        "海図をタップしてマークを置く"sv, // ja
        "해도를 눌러 위치를 표시하세요"sv, // ko
        "Dotknij mapy, aby ustawić znak"sv, // pl
        "Торкніться карти, щоб поставити мітку"sv, // uk
        "İşaret koymak için haritaya dokunun"sv, // tr
        "المس الخريطة لوضع العلامة"sv, // ar
        "Πατήστε τον χάρτη για το σημείο"sv, // el
        "点按海图设置标记"sv, // zh
        "برای گذاشتن نشانه نقشه را لمس کنید"sv, // fa
        "Додирните карту да поставите ознаку"sv, // sr
        "Klepnutím na mapu umístěte značku"sv, // cs
        "Atingeți harta pentru a pune marcajul"sv, // ro
        "Koppintson a térképre a jelöléshez"sv, // hu
    },
    {
        "Terrain follows tilt"sv, // en
        "Relieve según inclinación"sv, // es
        "Relief selon inclinaison"sv, // fr
        "Рельеф по наклону"sv, // ru
        "Relief nach Neigung"sv, // de
        "Relevo conforme inclinação"sv, // pt
        "Rilievo secondo inclinazione"sv, // it
        "Reliëf volgt helling"sv, // nl
        "Terreng følger helling"sv, // nb
        "Terräng följer lutning"sv, // sv
        "Maasto seuraa kallistusta"sv, // fi
        "傾斜に応じた地形"sv, // ja
        "기울기에 따른 지형"sv, // ko
        "Teren według nachylenia"sv, // pl
        "Рельєф за нахилом"sv, // uk
        "Eğime göre arazi"sv, // tr
        "التضاريس حسب الميل"sv, // ar
        "Ανάγλυφο κατά κλίση"sv, // el
        "地形随倾角变化"sv, // zh
        "ناهمواری تابع شیب"sv, // fa
        "Рељеф прати нагиб"sv, // sr
        "Terén podle sklonu"sv, // cs
        "Relief după înclinare"sv, // ro
        "Dőlésfüggő domborzat"sv, // hu
    },
    {
        "Terrain grid spacing"sv, // en
        "Paso de malla"sv, // es
        "Pas de grille"sv, // fr
        "Шаг сетки"sv, // ru
        "Gitterabstand"sv, // de
        "Passo da grade"sv, // pt
        "Passo griglia"sv, // it
        "Rasterafstand"sv, // nl
        "Rutenettavstand"sv, // nb
        "Rutavstånd"sv, // sv
        "Ruudukon väli"sv, // fi
        "格子間隔"sv, // ja
        "격자 간격"sv, // ko
        "Odstęp siatki"sv, // pl
        "Крок сітки"sv, // uk
        "Izgara aralığı"sv, // tr
        "تباعد الشبكة"sv, // ar
        "Βήμα πλέγματος"sv, // el
        "网格间距"sv, // zh
        "فاصله شبکه"sv, // fa
        "Размак мреже"sv, // sr
        "Rozteč mřížky"sv, // cs
        "Pas grilă"sv, // ro
        "Rácsköz"sv, // hu
    },
    {
        "Terrain opacity"sv, // en
        "Opacidad del terreno"sv, // es
        "Opacité du relief"sv, // fr
        "Непрозрачность"sv, // ru
        "Deckkraft"sv, // de
        "Opacidade do relevo"sv, // pt
        "Opacità terreno"sv, // it
        "Dekking terrein"sv, // nl
        "Terrengdekkevne"sv, // nb
        "Opacitet"sv, // sv
        "Peittävyys"sv, // fi
        "地形の不透明度"sv, // ja
        "지형 불투명도"sv, // ko
        "Krycie terenu"sv, // pl
        "Непрозорість"sv, // uk
        "Arazi opaklığı"sv, // tr
        "عتامة التضاريس"sv, // ar
        "Αδιαφάνεια"sv, // el
        "地形不透明度"sv, // zh
        "کدری زمین"sv, // fa
        "Непрозирност"sv, // sr
        "Krytí terénu"sv, // cs
        "Opacitate teren"sv, // ro
        "Fedettség"sv, // hu
    },
    {
        "Tide stations"sv, // en
        "Estaciones de marea"sv, // es
        "Stations de marée"sv, // fr
        "Посты приливов"sv, // ru
        "Gezeitenstationen"sv, // de
        "Estações de maré"sv, // pt
        "Stazioni di marea"sv, // it
        "Getijdenstations"sv, // nl
        "Tidevannsstasjoner"sv, // nb
        "Tidvattenstationer"sv, // sv
        "Vuorovesiasemat"sv, // fi
        "潮汐観測所"sv, // ja
        "조석 관측소"sv, // ko
        "Stacje pływów"sv, // pl
        "Пости припливів"sv, // uk
        "Gelgit istasyonları"sv, // tr
        "محطات المد والجزر"sv, // ar
        "Σταθμοί παλίρροιας"sv, // el
        "潮汐站"sv, // zh
        "ایستگاه‌های جزر و مد"sv, // fa
        "Станице плиме"sv, // sr
        "Slapové stanice"sv, // cs
        "Stații de maree"sv, // ro
        "Árapályállomások"sv, // hu
    },
    {
        "Tilt"sv, // en
        "Inclinación"sv, // es
        "Inclinaison"sv, // fr
        "Наклон"sv, // ru
        "Neigung"sv, // de
        "Inclinação"sv, // pt
        "Inclinazione"sv, // it
        "Helling"sv, // nl
        "Helling"sv, // nb
        "Lutning"sv, // sv
        "Kallistus"sv, // fi
        "傾斜"sv, // ja
        "기울기"sv, // ko
        "Nachylenie"sv, // pl
        "Нахил"sv, // uk
        "Eğim"sv, // tr
        "الميل"sv, // ar
        "Κλίση"sv, // el
        "倾斜"sv, // zh
        "شیب"sv, // fa
        "Нагиб"sv, // sr
        "Sklon"sv, // cs
        "Înclinare"sv, // ro
        "Dőlés"sv, // hu
    },
    {
        "Total"sv, // en
        "Total"sv, // es
        "Total"sv, // fr
        "Всего"sv, // ru
        "Gesamt"sv, // de
        "Total"sv, // pt
        "Totale"sv, // it
        "Totaal"sv, // nl
        "Totalt"sv, // nb
        "Totalt"sv, // sv
        "Yhteensä"sv, // fi
        "合計"sv, // ja
        "합계"sv, // ko
        "Łącznie"sv, // pl
        "Усього"sv, // uk
        "Toplam"sv, // tr
        "الإجمالي"sv, // ar
        "Σύνολο"sv, // el
        "总计"sv, // zh
        "مجموع"sv, // fa
        "Укупно"sv, // sr
        "Celkem"sv, // cs
        "Total"sv, // ro
        "Összesen"sv, // hu
    },
    {
        "UNITS UNKNOWN"sv, // en
        "UNID. DESCON."sv, // es
        "UNITÉ INCONNUE"sv, // fr
        "ЕД. НЕИЗВ."sv, // ru
        "EINHEIT UNKLAR"sv, // de
        "UNID. DESCON."sv, // pt
        "UNITÀ IGNOTE"sv, // it
        "EENH. ONBEKEND"sv, // nl
        "UKJENT ENHET"sv, // nb
        "OKÄND ENHET"sv, // sv
        "YKSIKKÖ AVOIN"sv, // fi
        "単位不明"sv, // ja
        "단위 미상"sv, // ko
        "JEDN. NIEZN."sv, // pl
        "ОД. НЕВІД."sv, // uk
        "BİRİM BELİRSİZ"sv, // tr
        "وحدة مجهولة"sv, // ar
        "ΑΓΝΩΣΤΗ ΜΟΝ."sv, // el
        "单位未知"sv, // zh
        "واحد نامشخص"sv, // fa
        "НЕПОЗН. ЈЕД."sv, // sr
        "NEZNÁMÉ JEDN."sv, // cs
        "UNITĂȚI NECUN."sv, // ro
        "ISMERETLEN"sv, // hu
    },
    {
        "US inland (USACE)"sv, // en
        "Interior EE. UU. (USACE)"sv, // es
        "Fluvial USA (USACE)"sv, // fr
        "Реки США (USACE)"sv, // ru
        "USA Binnen (USACE)"sv, // de
        "Interior EUA (USACE)"sv, // pt
        "Acque interne USA (USACE)"sv, // it
        "Binnenwater VS (USACE)"sv, // nl
        "USA innland (USACE)"sv, // nb
        "USA inland (USACE)"sv, // sv
        "USA sisävedet (USACE)"sv, // fi
        "米国内水面 (USACE)"sv, // ja
        "미국 내륙 (USACE)"sv, // ko
        "Śródlądowe USA (USACE)"sv, // pl
        "Річки США (USACE)"sv, // uk
        "ABD iç suları (USACE)"sv, // tr
        "مياه أمريكا الداخلية (USACE)"sv, // ar
        "Ποτάμια ΗΠΑ (USACE)"sv, // el
        "美国内河 (USACE)"sv, // zh
        "آب‌های داخلی آمریکا (USACE)"sv, // fa
        "Реке САД (USACE)"sv, // sr
        "Řeky USA (USACE)"sv, // cs
        "Ape interne SUA (USACE)"sv, // ro
        "USA belvizei (USACE)"sv, // hu
    },
    {
        "Unavailable"sv, // en
        "No disponible"sv, // es
        "Indisponible"sv, // fr
        "Недоступно"sv, // ru
        "Nicht verfügbar"sv, // de
        "Indisponível"sv, // pt
        "Non disponibile"sv, // it
        "Niet beschikbaar"sv, // nl
        "Utilgjengelig"sv, // nb
        "Ej tillgänglig"sv, // sv
        "Ei saatavilla"sv, // fi
        "利用不可"sv, // ja
        "사용 불가"sv, // ko
        "Niedostępna"sv, // pl
        "Недоступно"sv, // uk
        "Kullanılamıyor"sv, // tr
        "غير متاح"sv, // ar
        "Μη διαθέσιμο"sv, // el
        "不可用"sv, // zh
        "در دسترس نیست"sv, // fa
        "Недоступно"sv, // sr
        "Nedostupné"sv, // cs
        "Indisponibil"sv, // ro
        "Nem elérhető"sv, // hu
    },
    {
        "Undo"sv, // en
        "Deshacer"sv, // es
        "Annuler"sv, // fr
        "Отменить"sv, // ru
        "Rückgängig"sv, // de
        "Desfazer"sv, // pt
        "Annulla"sv, // it
        "Ongedaan"sv, // nl
        "Angre"sv, // nb
        "Ångra"sv, // sv
        "Kumoa"sv, // fi
        "元に戻す"sv, // ja
        "실행 취소"sv, // ko
        "Cofnij"sv, // pl
        "Скасувати"sv, // uk
        "Geri al"sv, // tr
        "تراجع"sv, // ar
        "Αναίρεση"sv, // el
        "撤销"sv, // zh
        "واگرد"sv, // fa
        "Опозови"sv, // sr
        "Zpět"sv, // cs
        "Anulează"sv, // ro
        "Visszavonás"sv, // hu
    },
    {
        "Unknown elevation"sv, // en
        "Elevación desconocida"sv, // es
        "Hauteur inconnue"sv, // fr
        "Высота неизвестна"sv, // ru
        "Höhe unbekannt"sv, // de
        "Altura desconhecida"sv, // pt
        "Altezza sconosciuta"sv, // it
        "Hoogte onbekend"sv, // nl
        "Ukjent høyde"sv, // nb
        "Okänd höjd"sv, // sv
        "Korkeus tuntematon"sv, // fi
        "高さ不明"sv, // ja
        "높이 알 수 없음"sv, // ko
        "Nieznana wysokość"sv, // pl
        "Висота невідома"sv, // uk
        "Yükseklik bilinmiyor"sv, // tr
        "ارتفاع غير معروف"sv, // ar
        "Άγνωστο ύψος"sv, // el
        "高度未知"sv, // zh
        "ارتفاع نامشخص"sv, // fa
        "Непозната висина"sv, // sr
        "Neznámá výška"sv, // cs
        "Înălțime necunoscută"sv, // ro
        "Ismeretlen magasság"sv, // hu
    },
    {
        "Updating view coverage"sv, // en
        "Actualizando cobertura"sv, // es
        "Mise à jour de la couverture"sv, // fr
        "Обновление покрытия"sv, // ru
        "Abdeckung aktualisieren"sv, // de
        "Atualizando cobertura"sv, // pt
        "Aggiornamento copertura"sv, // it
        "Dekking bijwerken"sv, // nl
        "Oppdaterer dekning"sv, // nb
        "Uppdaterar täckning"sv, // sv
        "Päivitetään kattavuutta"sv, // fi
        "表示範囲更新中"sv, // ja
        "범위 갱신 중"sv, // ko
        "Aktualizacja pokrycia"sv, // pl
        "Оновлення покриття"sv, // uk
        "Kapsam güncelleniyor"sv, // tr
        "تحديث التغطية"sv, // ar
        "Ενημέρωση κάλυψης"sv, // el
        "正在更新覆盖范围"sv, // zh
        "به‌روزرسانی پوشش"sv, // fa
        "Ажурирање покривености"sv, // sr
        "Aktualizace pokrytí"sv, // cs
        "Actualizare acoperire"sv, // ro
        "Lefedettség frissítése"sv, // hu
    },
    {
        "Vector"sv, // en
        "Vector"sv, // es
        "Vecteur"sv, // fr
        "Вектор"sv, // ru
        "Vektor"sv, // de
        "Vetor"sv, // pt
        "Vettore"sv, // it
        "Vector"sv, // nl
        "Vektor"sv, // nb
        "Vektor"sv, // sv
        "Vektori"sv, // fi
        "ベクトル"sv, // ja
        "벡터"sv, // ko
        "Wektor"sv, // pl
        "Вектор"sv, // uk
        "Vektör"sv, // tr
        "متجهي"sv, // ar
        "Διάνυσμα"sv, // el
        "矢量"sv, // zh
        "برداری"sv, // fa
        "Вектор"sv, // sr
        "Vektor"sv, // cs
        "Vector"sv, // ro
        "Vektor"sv, // hu
    },
    {
        "Vessel outline"sv, // en
        "Contorno del barco"sv, // es
        "Contour du bateau"sv, // fr
        "Контур судна"sv, // ru
        "Schiffsumriss"sv, // de
        "Contorno do barco"sv, // pt
        "Sagoma imbarcazione"sv, // it
        "Scheepsomtrek"sv, // nl
        "Fartøyomriss"sv, // nb
        "Fartygskontur"sv, // sv
        "Aluksen ääriviiva"sv, // fi
        "船体輪郭"sv, // ja
        "선박 윤곽"sv, // ko
        "Obrys statku"sv, // pl
        "Контур судна"sv, // uk
        "Gemi dış hattı"sv, // tr
        "محيط السفينة"sv, // ar
        "Περίγραμμα σκάφους"sv, // el
        "船体轮廓"sv, // zh
        "طرح شناور"sv, // fa
        "Обрис пловила"sv, // sr
        "Obrys plavidla"sv, // cs
        "Contur navă"sv, // ro
        "Hajó körvonala"sv, // hu
    },
    {
        "World"sv, // en
        "Mundo"sv, // es
        "Monde"sv, // fr
        "Мир"sv, // ru
        "Welt"sv, // de
        "Mundo"sv, // pt
        "Mondo"sv, // it
        "Wereld"sv, // nl
        "Verden"sv, // nb
        "Värld"sv, // sv
        "Maailma"sv, // fi
        "世界"sv, // ja
        "세계"sv, // ko
        "Świat"sv, // pl
        "Світ"sv, // uk
        "Dünya"sv, // tr
        "العالم"sv, // ar
        "Κόσμος"sv, // el
        "世界"sv, // zh
        "جهان"sv, // fa
        "Свет"sv, // sr
        "Svět"sv, // cs
        "Lume"sv, // ro
        "Világ"sv, // hu
    },
    {
        "World overview"sv, // en
        "Vista mundial"sv, // es
        "Vue mondiale"sv, // fr
        "Обзор мира"sv, // ru
        "Weltübersicht"sv, // de
        "Vista mundial"sv, // pt
        "Vista globale"sv, // it
        "Wereldoverzicht"sv, // nl
        "Verdensoversikt"sv, // nb
        "Världsöversikt"sv, // sv
        "Maailmankartta"sv, // fi
        "世界全図"sv, // ja
        "세계 개요"sv, // ko
        "Widok świata"sv, // pl
        "Огляд світу"sv, // uk
        "Dünya görünümü"sv, // tr
        "نظرة عالمية"sv, // ar
        "Παγκόσμια προβολή"sv, // el
        "世界概览"sv, // zh
        "نمای جهان"sv, // fa
        "Преглед света"sv, // sr
        "Přehled světa"sv, // cs
        "Vedere globală"sv, // ro
        "Világnézet"sv, // hu
    },
    {
        "Worldwide draft relief"sv, // en
        "Relieve mundial preliminar"sv, // es
        "Relief mondial provisoire"sv, // fr
        "Черновой рельеф мира"sv, // ru
        "Weltweites Grobrelief"sv, // de
        "Relevo mundial preliminar"sv, // pt
        "Rilievo mondiale preliminare"sv, // it
        "Grof wereldreliëf"sv, // nl
        "Grovt verdensrelieff"sv, // nb
        "Grov världsrelief"sv, // sv
        "Maailman karkea maasto"sv, // fi
        "世界概略地形"sv, // ja
        "세계 개략 지형"sv, // ko
        "Zgrubna rzeźba świata"sv, // pl
        "Чорновий рельєф світу"sv, // uk
        "Dünya arazi taslağı"sv, // tr
        "تضاريس عالمية أولية"sv, // ar
        "Πρόχειρο παγκόσμιο ανάγλυφο"sv, // el
        "全球粗略地形"sv, // zh
        "ناهمواری تقریبی جهان"sv, // fa
        "Нацрт рељефа света"sv, // sr
        "Hrubý reliéf světa"sv, // cs
        "Relief mondial preliminar"sv, // ro
        "Vázlatos világdomborzat"sv, // hu
    },
    {
        "unknown"sv, // en
        "desconocido"sv, // es
        "inconnu"sv, // fr
        "неизвестно"sv, // ru
        "unbekannt"sv, // de
        "desconhecido"sv, // pt
        "sconosciuto"sv, // it
        "onbekend"sv, // nl
        "ukjent"sv, // nb
        "okänd"sv, // sv
        "tuntematon"sv, // fi
        "不明"sv, // ja
        "미상"sv, // ko
        "nieznane"sv, // pl
        "невідомо"sv, // uk
        "bilinmiyor"sv, // tr
        "مجهول"sv, // ar
        "άγνωστο"sv, // el
        "未知"sv, // zh
        "نامشخص"sv, // fa
        "непознато"sv, // sr
        "neznámé"sv, // cs
        "necunoscut"sv, // ro
        "ismeretlen"sv, // hu
    },
};
